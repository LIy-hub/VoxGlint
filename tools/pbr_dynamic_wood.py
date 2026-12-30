"""Full-size offline DYN1 candidates for sign, shelf and related block models.

This is NOT a TerrainAtlas material admission change. UV rectangles are resolved
from actual vanilla model faces, inherited templates and texture aliases.
Relief only compares pixels with identical UV-island membership and material;
source alpha and full decoded dimensions remain unchanged.
"""
import argparse
import hashlib
from io import BytesIO
import json
from pathlib import Path
from zipfile import ZipFile

import numpy as np
from PIL import Image

SPECIES="acacia bamboo birch cherry crimson dark_oak jungle mangrove oak pale_oak poplar spruce warped".split()
# Actual selected 26.3 inventory has 13 species x 3.
NAMES=tuple(f"{s}_{kind}" for s in SPECIES for kind in ("sign","hanging_sign","shelf"))+(
    "shelf_mushroom_stage0","shelf_mushroom_stage1","straw_bed",
    "item_frame","glow_item_frame","frogspawn")
PARTICLE_ONLY=("shelf_mushroom_particle","straw_bed_particle")
NEUTRAL=np.array([128,128,0,255,0,255],dtype=np.uint8)

def _up(a):return np.asarray(a).repeat(4,0).repeat(4,1)

def _shift(a,dy,dx):
    h,w=a.shape
    out=np.zeros_like(a)
    out[max(0,dy):min(h,h+dy),max(0,dx):min(w,w+dx)]=a[max(0,-dy):min(h,h-dy),max(0,-dx):min(w,w-dx)]
    return out

def _model_key(s):
    return s.removeprefix("minecraft:")

def model_faces(jar, names=NAMES):
    """Return exact UV rects per selected block sprite and face-model evidence."""
    models={}
    for path in jar.namelist():
        prefix="assets/minecraft/models/"
        if path.startswith(prefix+"block/") and path.endswith(".json"):
            models[path[len(prefix):-5]]=json.loads(jar.read(path))
    def inherited(key,seen=None):
        seen=set() if seen is None else seen
        if key in seen:raise ValueError(f"cyclic model {key}")
        seen.add(key)
        model=models[key]
        parent=_model_key(model.get("parent",""))
        textures,elements=({},[])
        if parent in models:textures,elements=inherited(parent,seen)
        textures.update(model.get("textures",{}))
        if "elements" in model:elements=model["elements"]
        return textures,elements
    selected=set(names); rectangles={n:set() for n in names}; references={n:set() for n in names}
    for key in models:
        textures,elements=inherited(key)
        def resolve(value):
            seen=set()
            while isinstance(value,str) and value.startswith("#"):
                if value in seen:return None
                seen.add(value);value=textures.get(value[1:])
            if not isinstance(value,str):return None
            path=_model_key(value)
            return path[6:] if path.startswith("block/") else None
        for elem in elements:
            for direction,face in elem.get("faces",{}).items():
                n=resolve(face.get("texture"))
                if n not in selected:continue
                references[n].add(key)
                uv=face.get("uv")
                if uv is None:
                    # Vanilla default block face UV formulas; use exact face
                    # rectangle derived from its cuboid, not UV guessing.
                    x0,y0,z0=elem["from"]; x1,y1,z1=elem["to"]
                    implicit={
                        "down":[x0,16-z1,x1,16-z0],"up":[x0,z0,x1,z1],
                        "north":[16-x1,16-y1,16-x0,16-y0],
                        "south":[x0,16-y1,x1,16-y0],
                        "west":[z0,16-y1,z1,16-y0],
                        "east":[16-z1,16-y1,16-z0,16-y0],
                    }
                    uv=implicit[direction]
                x0,y0,x1,y1=uv
                rectangles[n].add((min(x0,x1),min(y0,y1),max(x0,x1),max(y0,y1)))
    return {n:sorted(rectangles[n]) for n in names},{n:sorted(references[n]) for n in names}

def island_map(w,h,rectangles):
    """Stable per-texel labels; UV membership, including overlaps, defines edges."""
    yy,xx=np.indices((h,w))
    u=(xx+.5)*16/w;v=(yy+.5)*16/h
    # Different membership sets prohibit any across-face derivatives, even
    # when two independent UV rectangles are adjacent and fully opaque.
    masks=[(u>=x0)&(u<x1)&(v>=y0)&(v<y1) for x0,y0,x1,y1 in sorted(set(map(tuple,rectangles)))]
    memberships=np.stack(masks,-1) if masks else np.zeros((h,w,1),bool)
    _,labels=np.unique(memberships.reshape(h*w,-1),axis=0,return_inverse=True)
    return labels.reshape(h,w)+1

def bake(name,src,rectangles):
    if name not in NAMES:raise ValueError(name)
    src=np.asarray(src); expected=64 if name=="straw_bed" else 16 if name in ("item_frame","glow_item_frame","frogspawn") else 32
    if src.shape != (expected,expected,4) or src.dtype!=np.uint8 or not np.all(np.isin(src[...,3],(0,255))):
        raise ValueError(f"{name}: expected static native RGBA8 with binary alpha")
    visible=src[...,3]==255
    if not visible.any() or not rectangles:raise ValueError("empty image or geometry")
    size=expected; yy,xx=np.indices((size,size));rgb=src[...,:3].astype(float)
    r,g,b=rgb.transpose(2,0,1)
    lum=rgb@np.array([.2126,.7152,.0722]);lo,hi=np.percentile(lum[visible],[5,95])
    tone=np.where(visible,np.clip((lum-lo)/max(8,hi-lo),0,1),0)
    island=island_map(size,size,rectangles)
    h=np.zeros_like(tone);rough=np.full_like(tone,.65);pore=np.full_like(tone,.46);metal=np.zeros_like(tone)
    material=np.ones_like(island)
    detail=.004
    vertical=False
    def assign(mask,roughness,porosity,height=0,metalness=0,code=2):
        rough[mask]=roughness;pore[mask]=porosity;h[mask]=height;metal[mask]=metalness;material[mask]=code
    if name.endswith("_hanging_sign"):
        # Metallic chain palette is isolated spatially from the wooden plank.
        # The board and edge surfaces remain flat, not a recess at each UV edge.
        chain=(yy<14)&(xx>=20)&(b>g+8)&(g>r+3)&(lum<115)&visible
        assign(chain,.48,.025,metalness=.90,code=2)
        rough[~chain]=.64;pore[~chain]=.44
    elif name.endswith("_sign"):
        # Board and post are distinct UV islands. Dark plank lines are
        # recessed only at the actual authored board seam rows.
        front=(xx<26)&(((yy<14)&(yy>0))|((yy>=16)&(yy<28)))
        candidate=front&np.isin(yy,[1,5,9,13,19,23,27])&(tone<.48)
        h[candidate]=-.055;rough[candidate]=.73;pore[candidate]=.58
        vertical=True
    elif name.endswith("_shelf"):
        # Three carved slots in the front face; connected sides and back
        # use another UV half. Colored decor stays planar.
        openings=(xx<16)&(yy>=4)&(yy<11)&np.isin(xx,[1,2,3,4,6,7,8,9,11,12,13,14])
        dark=openings&(tone<.52)
        h[dark]=-.09;rough[dark]=.77;pore[dark]=.61
    elif name.startswith("shelf_mushroom_stage"):
        # Thick fibrous caps. Local structural contrast only; no deep noise.
        rough[:]=.78;pore[:]=.59
        pale=(r>195)&(g>135)&(b>80)&visible
        assign(pale,.71,.49,.018,code=2)
        detail=.006
    elif name=="straw_bed":
        # Straw fibers and reddish bindings. Existing individual UV face
        # boundaries, not image rectangle corners, constrain their gradients.
        rough[:]=.92;pore[:]=.85;detail=.009
        ties=(r>g+55)&(g<105)&visible
        assign(ties,.83,.66,.035,code=2)
    elif name in ("item_frame","glow_item_frame"):
        # Frame wood and inset backing separated in the real geometry. No fake
        # illumination: glow item's actual emissive behavior remains dynamic.
        backing=(xx>=3)&(xx<13)&(yy>=3)&(yy<13)
        assign(backing,.82,.58,-.035,code=2)
    elif name=="frogspawn":
        # The aquatic egg sprite is a discrete gel material. Neutral planar
        # normal; avoid inventing opaque bumps or specular optics not measured.
        rough[:]=.36;pore[:]=.10;detail=0
        dark=(tone<.16)&visible
        assign(dark,.45,.12,code=2)
    # Refuse crossings between different UV memberships and alpha masks.
    # Material IDs intentionally allow sharp semantic transitions only in
    # scalar properties; tangent slopes do not infer geometry across them.
    valid_region=visible
    accum=np.zeros_like(tone);count=np.zeros_like(tone)
    if name.startswith("shelf_mushroom_stage") or name=="straw_bed":
        for dy,dx in ((1,0),(-1,0),(0,1),(0,-1)):
            compatible=valid_region&_shift(valid_region,dy,dx)&(island==_shift(island,dy,dx))&(material==_shift(material,dy,dx))
            accum+=np.where(compatible,_shift(tone,dy,dx),0);count+=compatible
        h+=np.where(count>0,(tone-accum/np.maximum(count,1))*.03,0)
    dx=np.zeros((size*4,size*4));dy=np.zeros_like(dx);cavity=np.zeros_like(tone);ct=np.zeros_like(tone)
    Y,X=np.indices(dx.shape);interior=visible.copy()
    for oy,ox,axis,sgn in ((0,1,1,1),(0,-1,1,-1),(1,0,0,1),(-1,0,0,-1)):
        valid=visible&_shift(visible,oy,ox)&(island==_shift(island,oy,ox))&(material==_shift(material,oy,ox))
        interior &= valid
        delta=np.where(valid,_shift(h,oy,ox)-h,0)
        face=(X if axis==1 else Y)%4==(0 if sgn==1 else 3)
        target=dx if axis==1 else dy
        target+=_up(delta)*face*sgn*2.4
        cavity+=np.maximum(delta,0);ct+=valid
    rng=np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:8],"big"))
    phase=_up(rng.uniform(0,2*np.pi,(size,size)))
    dx+=_up(interior)*detail*np.cos((X%4+.5)*np.pi/2+phase)*(1 if vertical else .6)
    dy+=_up(interior)*detail*np.cos((Y%4+.5)*np.pi/2+phase)*(.45 if vertical else 1)
    norm=np.sqrt(1+dx*dx+dy*dy)
    ao=1-.15*np.clip(_up(cavity/np.maximum(ct,1)),0,1)
    out=np.rint(255*np.stack([.5+.5*dx/norm,.5+.5*dy/norm,_up(np.clip(pore,0,1)),_up(np.clip(rough,.18,.98))**2,_up(metal),ao],axis=-1)).astype(np.uint8)
    out[~_up(visible)]=NEUTRAL
    return out

def candidate(client, output):
    from pbr_native import NativeRecord,encode_native,decode_native
    output=Path(output);records=[];proof={}
    with ZipFile(client) as z:
        rectangles,refs=model_faces(z,(*NAMES,*PARTICLE_ONLY))
        assert all(refs[n] for n in NAMES)
        assert all(not refs[n] for n in PARTICLE_ONLY)
        files=set(z.namelist())
        for name in NAMES:
            p=f"assets/minecraft/textures/block/{name}.png"
            if p+".mcmeta" in files and "animation" in json.loads(z.read(p+".mcmeta")):
                raise ValueError("animated source")
            rgba=np.array(Image.open(BytesIO(z.read(p))).convert("RGBA"))
            maps=bake(name,rgba,rectangles[name]);height,width=rgba.shape[:2]
            rgba[rgba[...,3]==0]=0
            fp=hashlib.sha256(rgba.tobytes()).digest()
            records.append(NativeRecord("block/"+name,fp,width,height,width*4,height*4,maps.tobytes()))
            proof[name]={"models":refs[name],"uv_rectangles":rectangles[name],"native":[width,height],"status":"offline_only"}
    content=encode_native(records)
    decode_native(content)
    output.parent.mkdir(parents=True,exist_ok=True)
    output.write_bytes(content)
    output.with_suffix(output.suffix+".json").write_text(json.dumps({"records":proof,"particle_only":PARTICLE_ONLY,"status":"not_runtime"},indent=2)+"\n")
    return len(records)

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("client",type=Path)
    parser.add_argument("--output",type=Path,required=True)
    args=parser.parse_args()
    print("Offline dynamic wood candidates",candidate(args.client,args.output))
