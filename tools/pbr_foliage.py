"""Offline candidate maps for the inventoried 26.3 foliage/plant atlas.

The source RGBA remains authoritative; binary cutouts are never converted to
recesses. All contour derivatives are zero against uncovered texels, no normal,
AO, chroma, or roughness filter reads across the silhouette. Runtime mip/WPO,
alpha cutoff, tint and two-sided handling are intentionally not changed here.
"""
import argparse
from dataclasses import dataclass
import hashlib
from io import BytesIO
import json
from pathlib import Path
from zipfile import ZipFile

import numpy as np
from PIL import Image
from pbr_container import header, parse

# Explicit families, rather than broad suffix matching on arbitrary resource pack names.
FAMILIES={
"leaf": """acacia_leaves azalea_leaves azalea_plant azalea_side azalea_top bamboo_large_leaves bamboo_small_leaves big_dripleaf_side big_dripleaf_tip big_dripleaf_top birch_leaves bush cherry_leaves dark_oak_leaves flowering_azalea_leaves flowering_azalea_side flowering_azalea_top jungle_leaves leaf_litter lily_pad mangrove_leaves orange_poplar_leaves pale_oak_leaves potted_azalea_bush_plant potted_azalea_bush_side potted_azalea_bush_top potted_flowering_azalea_bush_plant potted_flowering_azalea_bush_side potted_flowering_azalea_bush_top red_poplar_leaves red_shrub small_dripleaf_side small_dripleaf_top spruce_leaves yellow_poplar_leaves""".split(),
"blade": """acacia_sapling attached_melon_stem attached_pumpkin_stem bamboo_singleleaf bamboo_stage0 big_dripleaf_stem birch_sapling cave_vines cave_vines_plant cherry_sapling dark_oak_sapling fern firefly_bush jungle_sapling large_fern_bottom large_fern_top mangrove_propagule mangrove_propagule_hanging melon_stem nether_sprouts oak_sapling pale_oak_sapling pink_petals_stem poplar_sapling pumpkin_stem short_dry_grass short_grass small_dripleaf_stem_bottom small_dripleaf_stem_top spruce_sapling sugar_cane tall_dry_grass tall_grass_bottom tall_grass_top twisting_vines twisting_vines_plant vine weeping_vines weeping_vines_plant wildflowers_stem""".split(),
"flower": """allium azure_bluet blue_orchid cactus_flower closed_eyeblossom cornflower dandelion golden_dandelion lilac_bottom lilac_top open_eyeblossom orange_tulip oxeye_daisy peony_bottom peony_top pink_petals pink_tulip poppy red_tulip rose_bush_bottom rose_bush_top spore_blossom spore_blossom_base sunflower_back sunflower_bottom sunflower_front sunflower_top torchflower white_tulip wildflowers wither_rose""".split(),
"culm":["bamboo_stalk"],
"root": """crimson_roots crimson_roots_pot dead_bush hanging_roots mangrove_roots_side mangrove_roots_top warped_roots warped_roots_pot""".split(),
"coral": """brain_coral brain_coral_fan bubble_coral bubble_coral_fan fire_coral fire_coral_fan horn_coral horn_coral_fan tube_coral tube_coral_fan""".split(),
"fungus": """brown_mushroom crimson_fungus red_mushroom warped_fungus""".split(),
"cactus": """cactus_bottom cactus_side cactus_top""".split(),
"crop": """beetroots_stage0 beetroots_stage1 beetroots_stage2 beetroots_stage3 carrots_stage0 carrots_stage1 carrots_stage2 carrots_stage3 potatoes_stage0 potatoes_stage1 potatoes_stage2 potatoes_stage3 torchflower_crop_stage0 torchflower_crop_stage1 wheat_stage0 wheat_stage1 wheat_stage2 wheat_stage3 wheat_stage4 wheat_stage5 wheat_stage6 wheat_stage7""".split(),
"chorus": """chorus_flower chorus_flower_dead chorus_plant""".split(),
"crop_fruit": """cocoa_stage0 cocoa_stage1 cocoa_stage2 nether_wart_stage0 nether_wart_stage1 nether_wart_stage2 pitcher_crop_bottom pitcher_crop_bottom_stage_1 pitcher_crop_bottom_stage_2 pitcher_crop_bottom_stage_3 pitcher_crop_bottom_stage_4 pitcher_crop_side pitcher_crop_top pitcher_crop_top_stage_3 pitcher_crop_top_stage_4 sweet_berry_bush_stage0 sweet_berry_bush_stage1 sweet_berry_bush_stage2 sweet_berry_bush_stage3""".split(),
"dead_coral": """dead_brain_coral dead_brain_coral_fan dead_bubble_coral dead_bubble_coral_fan dead_fire_coral dead_fire_coral_fan dead_horn_coral dead_horn_coral_fan dead_tube_coral dead_tube_coral_fan""".split(),
"pot":["flower_pot"],
"moss": """pale_hanging_moss pale_hanging_moss_tip pale_moss_carpet pale_moss_carpet_side_small pale_moss_carpet_side_tall""".split(),
}
FAMILY={name: family for family,names in FAMILIES.items() for name in names}
NAMES=tuple(sorted(FAMILY))
if len(NAMES)!=192 or sum(map(len,FAMILIES.values()))!=len(NAMES):
    raise ValueError("foliage candidate inventory is not exact")
NEUTRAL=np.array([128,128,0,255,0,255],dtype=np.uint8)

@dataclass(frozen=True)
class Profile:
    rough: float
    porosity: float
    relief: float
    detail: float
    ao: float

PROFILES={
    "leaf":Profile(.58,.23,.055,.006,.10),
    "blade":Profile(.68,.29,.035,.003,.09),
    "flower":Profile(.68,.30,.038,.004,.10),
    "culm":Profile(.58,.30,.085,.004,.13),
    "root":Profile(.86,.76,.085,.005,.20),
    "coral":Profile(.58,.34,.10,.006,.18),
    "dead_coral":Profile(.89,.77,.105,.006,.23),
    "fungus":Profile(.72,.55,.065,.005,.13),
    "cactus":Profile(.50,.19,.095,.004,.12),
    "crop":Profile(.74,.39,.040,.003,.09),
    "chorus":Profile(.75,.51,.095,.005,.17),
    "crop_fruit":Profile(.58,.27,.057,.004,.12),
    "pot":Profile(.82,.51,.045,.003,.14),
    "moss":Profile(.91,.80,.055,.007,.14),
}

def up(a): return np.asarray(a).repeat(4,0).repeat(4,1)

def _neighbor(a,dy,dx):
    """No wrap: many sprites occupy only a subrectangle of their model UV."""
    out=np.zeros_like(a)
    ys=slice(max(0,dy),min(16,16+dy))
    xs=slice(max(0,dx),min(16,16+dx))
    sy=slice(max(0,-dy),min(16,16-dy))
    sx=slice(max(0,-dx),min(16,16-dx))
    out[ys,xs]=a[sy,sx]
    return out

def _local_contrast(field,opaque,axes):
    total=np.zeros_like(field); count=np.zeros_like(field)
    for dy,dx in axes:
        pair=opaque&_neighbor(opaque,dy,dx)
        total+=np.where(pair,_neighbor(field,dy,dx),0)
        count+=pair
    return np.where(count>0,field-total/np.maximum(count,1),0)

def _faces(name,src,opaque):
    family=FAMILY[name]
    p=PROFILES[family]
    rgb=src[...,:3].astype(float)
    r,g,b=rgb.transpose(2,0,1)
    lum=rgb@np.array([.2126,.7152,.0722])
    low,high=np.percentile(lum[opaque],[10,90])
    tone=np.where(opaque,np.clip((lum-low)/max(high-low,16),0,1),0)
    dirs=((-1,0),(1,0),(0,-1),(0,1))
    contrast=_local_contrast(tone,opaque,dirs)
    fiber=_local_contrast(tone,opaque,((0,-1),(0,1)))
    h=p.relief*np.clip(contrast,-.6,.6)
    rough=np.full((16,16),p.rough)
    pore=np.full((16,16),p.porosity)
    vertical=False

    # Use only localized neighbor contrast (not a whole-image luminance height).
    # Plant-family profiles intentionally distinguish waxy leaves, fibers, petals,
    # fruit, moisture-retaining tissue, mineral skeleton and fired clay.
    green=(g>=r+8)&(g>=b+5)&opaque
    if family=="leaf":
        # Leaf lamina and vein folds. Cherry/colored fall foliage changes hue
        # but does not turn metallic or acquire a new relief topology.
        h=p.relief*np.clip(.55*contrast+.45*fiber,-.6,.6)
        rough-=.07*tone
        if name=="leaf_litter":rough+=.23;pore+=.22;h*=.65
        if name.startswith("flowering_azalea") or "flowering_azalea" in name:
            bloom=(r>g+20)&(b>g+8)&opaque
            rough[bloom]+=.12;pore[bloom]+=.08;h[bloom]*=.55
    elif family in ("blade","culm"):
        vertical=True
        h=p.relief*np.clip(.85*fiber+.15*contrast,-.65,.65)
        if "dry_grass" in name or name=="dead_bush":
            rough+=.17;pore+=.22
        if name.startswith(("cave_vines","twisting_vines","weeping_vines")):
            rough-=.09
    elif family=="flower":
        # Petals and green stalks react differently. Hue is a narrow material
        # discriminator; bloom heights do not simply follow RGB brightness.
        petal=opaque&~green
        rough[green]=.57;pore[green]=.24
        rough[petal]=.72;pore[petal]=.40
        h=np.where(green,.045*np.clip(fiber,-.5,.5),.025*np.clip(contrast,-.5,.5))
        if name=="golden_dandelion":rough[petal]=.52 # not metallic gold.
    elif family=="root":
        vertical=True
        h=p.relief*np.clip(.70*fiber+.30*contrast,-.65,.65)
        rough+=.06*np.maximum(-contrast,0)
    elif family in ("coral","dead_coral"):
        h=p.relief*np.clip(contrast,-.65,.65)
        rough+=.08*np.maximum(-contrast,0)
        pore+=.10*np.maximum(-contrast,0)
        if "_fan" in name:h*=.70
    elif family=="fungus":
        # Cap surface versus supporting stalk; shape position avoids painting
        # the cap's dark colored spots as deep holes.
        y=np.indices((16,16))[0]
        cap=y<np.median(y[opaque])
        rough[cap]=.63;pore[cap]=.45
        rough[~cap]=.79;pore[~cap]=.65
        h=np.where(cap,.05*np.clip(contrast,-.5,.5),.04*np.clip(fiber,-.5,.5))
    elif family=="cactus":
        vertical=name=="cactus_side"
        h=p.relief*np.clip(fiber if vertical else contrast,-.65,.65)
        if not vertical:rough+=.12;pore+=.07
    elif family=="crop":
        vertical=True
        h=p.relief*np.clip(fiber,-.55,.55)
        if name.startswith("wheat_stage") and int(name[-1])>=5:
            rough+=.15;pore+=.16
    elif family=="crop_fruit":
        # Fruit, pod, or swelling versus attached green plant tissue.
        rough[green]=.61;pore[green]=.27
        if name.startswith("nether_wart"):rough[:]=.73;pore[:]=.46
        if name.startswith("pitcher_crop"):rough[~green]=.65;pore[~green]=.34
        if name.startswith("cocoa"):
            h=.075*np.clip(fiber,-.6,.6);rough+=.08
        if name.startswith("sweet_berry_bush"):
            berry=(r>g+25)&(r>b+24)&opaque
            rough[berry]=.38;pore[berry]=.16
            rough[~berry]=.60;pore[~berry]=.25
            h[berry]*=.55
    elif family=="chorus":
        h=p.relief*np.clip(contrast,-.6,.6)
        if name.endswith("_dead"):rough+=.11;pore+=.10
    elif family=="pot":
        # Fired clay bowl has subtle planar relief without leaf-fiber grain.
        h=.025*np.clip(contrast,-.4,.4)
    elif family=="moss":
        h=p.relief*np.clip(contrast,-.5,.5)
        vertical="hanging" in name
    return h,rough,pore,p,vertical

def bake(name,src):
    if name not in FAMILY: raise ValueError(f"{name}: not an inventoried plant material")
    src=np.asarray(src)
    if src.shape!=(16,16,4) or src.dtype!=np.uint8:
        raise ValueError(f"{name}: expected 16x16 RGBA8")
    if not np.all(np.isin(src[...,3],(0,255))):
        raise ValueError(f"{name}: fractional alpha requires separate translucent path")
    opaque=src[...,3]==255
    if not opaque.any():raise ValueError(f"{name}: empty alpha mask")

    h,rough,pore,p,vertical=_faces(name,src,opaque)
    # Pairwise derivative on the original opaque grid. A missing neighbour
    # contributes exactly zero; no contour depression, no across-gap value.
    v=up(opaque)
    dx=np.zeros((64,64));dy=np.zeros_like(dx)
    cells=up(h)
    cavity=np.zeros((16,16)); count=np.zeros_like(cavity)
    for ddy,ddx,axis,sign in ((0,1,1,1),(0,-1,1,-1),(1,0,0,1),(-1,0,0,-1)):
        valid=opaque&_neighbor(opaque,ddy,ddx)
        delta=np.where(valid,_neighbor(h,ddy,ddx)-h,0)
        # The one 64-grid sample on this side of the original texel is the
        # shoulder. The adjacent valid texel gets its own matching shoulder.
        yy,xx=np.indices((64,64))
        edge=(xx if axis==1 else yy)%4==(0 if sign==1 else 3)
        dest=dx if axis==1 else dy
        dest+=up(delta)*edge*sign*2.4
        cavity+=np.maximum(delta,0);count+=valid
    # Deterministic within-texel micrograin, no spatial filter across alpha.
    # At transparent-adjacent cells disable all micrograin; isolated opaque
    # pixels remain neutral in the tangent channels and AO.
    interior=opaque.copy()
    for ddy,ddx in ((0,1),(0,-1),(1,0),(-1,0)):
        interior &= _neighbor(opaque,ddy,ddx)
    yy,xx=np.indices((64,64))
    rng=np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:8],"big"))
    phase=up(rng.uniform(0,2*np.pi,(16,16)))
    # Disjoint texel-local sinusoid using only the interior alpha mask.
    # No random map, blur, or neighbor samples leak from invisible texels.
    dx+=up(interior)*p.detail*np.cos((xx%4+.5)*np.pi/2+phase)*(1 if vertical else .65)
    dy+=up(interior)*p.detail*np.cos((yy%4+.5)*np.pi/2+phase)*(.45 if vertical else .65)
    norm=np.sqrt(1+dx*dx+dy*dy)
    ao=1-p.ao*np.clip(up(cavity/np.maximum(count,1)),0,1)
    out=np.rint(255*np.stack([.5+.5*dx/norm,.5+.5*dy/norm,
          up(np.clip(pore,0,1)),up(np.clip(rough,.18,.98))**2,
          np.zeros((64,64)),ao],axis=-1)).astype(np.uint8)
    out[~v]=NEUTRAL
    return out

def candidate(client,output,inventory):
    root=Path(client)
    data=json.loads(Path(inventory).read_text(encoding="utf-8"))
    expected={n.removeprefix("block/") for n in data["categories"]["foliage_plant"]}
    if expected!=set(NAMES):raise ValueError("inventory drift")
    output=Path(output)
    records=[];metadata=[]
    with ZipFile(root) as jar:
        files=set(jar.namelist()); refs=set()
        for p in files:
            if p.startswith("assets/minecraft/models/block/") and p.endswith(".json"):
                model=json.loads(jar.read(p))
                refs.update(v.removeprefix("minecraft:").removeprefix("block/") for v in model.get("textures",{}).values() if isinstance(v,str) and not v.startswith("#"))
        for name in NAMES:
            resource=f"assets/minecraft/textures/block/{name}.png"
            metadata_json=json.loads(jar.read(resource+".mcmeta")) if resource+".mcmeta" in files else {}
            if "animation" in metadata_json:raise ValueError(f"{name}: animated")
            if name not in refs:raise ValueError(f"{name}: no model texture reference")
            src=np.array(Image.open(BytesIO(jar.read(resource))).convert("RGBA"))
            tile=bake(name,src)
            src[src[:,:,3]==0]=0
            digest=hashlib.sha256(src.tobytes()).digest()
            key=name.encode("ascii")
            records.append(bytes([len(key)])+key+digest+tile.tobytes())
            metadata.append({"name":name,"family":FAMILY[name],"binary_alpha":bool((src[...,3]==0).any()),"texture_metadata":metadata_json.get("texture",{}),"status":"offline_only_runtime_unverified"})
    content=header(len(records))+b"".join(records)
    assert set(parse(content))==set(NAMES)
    output.parent.mkdir(parents=True,exist_ok=True)
    output.write_bytes(content)
    output.with_suffix(output.suffix+".json").write_text(json.dumps({"count":len(records),"client_sha256":hashlib.sha256(root.read_bytes()).hexdigest(),"records":metadata},indent=2)+"\n")
    return len(records)

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("client",type=Path)
    parser.add_argument("--output",type=Path,required=True)
    parser.add_argument("--inventory",type=Path,default=Path(__file__).resolve().parents[1]/"docs/pbr-inventory-26.3.json")
    args=parser.parse_args()
    print("Offline foliage candidates:",candidate(args.client,args.output,args.inventory))
