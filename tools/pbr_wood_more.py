"""Authored opaque wood/crafted-material auxiliary maps, static block sprites.

Masks are explicit texture-space structure: not a generalized height-from-luma
conversion. Never include transparent or animated textures. Opaque door faces
are separately identified because game-side cutout-layer admission is a
different question from source alpha.
"""
import hashlib
import numpy as np

WOOD_OBJECT_NAMES = """
barrel_side barrel_top barrel_top_open
bee_nest_bottom bee_nest_front bee_nest_front_honey bee_nest_side bee_nest_top
beehive_front beehive_front_honey
bookshelf chiseled_bookshelf_empty chiseled_bookshelf_occupied
cartography_table_side1 cartography_table_side2 cartography_table_side3 cartography_table_top
crafting_table_front crafting_table_side crafting_table_top
fletching_table_front fletching_table_side fletching_table_top
lectern_base lectern_front lectern_sides lectern_top
loom_bottom loom_front loom_side loom_top
note_block jukebox_side jukebox_top
muddy_mangrove_roots_side muddy_mangrove_roots_top
""".split()
OPAQUE_DOOR_NAMES = """
birch_door_bottom birch_door_top birch_trapdoor bamboo_door_bottom
crimson_door_bottom crimson_door_top dark_oak_door_bottom dark_oak_door_top dark_oak_trapdoor
jungle_door_bottom mangrove_door_bottom mangrove_door_top oak_door_bottom
pale_oak_door_bottom pale_oak_door_top pale_oak_trapdoor poplar_door_bottom
spruce_door_bottom spruce_door_top spruce_trapdoor warped_door_bottom warped_door_top
""".split()
NAMES=WOOD_OBJECT_NAMES+OPAQUE_DOOR_NAMES


def bake(name, src):
    from bake_vanilla_pbr import blur, facets, relief
    if name not in NAMES:
        raise ValueError(name)
    src=np.asarray(src)
    if src.shape!=(16,16,4) or src.dtype!=np.uint8 or np.any(src[...,3]!=255):
        raise ValueError(f"{name}: expected opaque static RGBA8")
    rgb=src[...,:3].astype(float)
    r,g,b=rgb.transpose(2,0,1)
    luma=rgb@np.array([.2126,.7152,.0722])
    lo,hi=np.percentile(luma,[2,98])
    tone=np.clip((luma-lo)/max(1.,hi-lo),0.,1.)
    y,x=np.indices((16,16))
    def up(a): return np.asarray(a).repeat(4,0).repeat(4,1)
    def box(x0,y0,x1,y1): return (x>=x0)&(x<=x1)&(y>=y0)&(y<=y1)
    def border(x0,y0,x1,y1):
        return box(x0,y0,x1,y1)&~box(x0+1,y0+1,x1-1,y1-1)
    def rows(*r): return np.isin(y,r)
    def cols(*c): return np.isin(x,c)
    rng=np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:8],"big"))
    noise=rng.standard_normal((64,64))
    fine=blur(noise,2)
    grain=blur(noise,8,(1,))
    h=np.zeros_like(tone)
    rough=.68-.07*tone
    pore=np.full((16,16),.52)
    metal=np.zeros_like(tone)
    detailmask=np.ones_like(tone)
    def recess(mask,depth=.16):
        h[mask]-=depth
        rough[mask]+=.09
        pore[mask]+=.17
        detailmask[mask]=0
    def coat(mask,roughness,porosity,height=0,metalness=0):
        h[mask]=height;rough[mask]=roughness;pore[mask]=porosity
        detailmask[mask]=0;metal[mask]=metalness

    if name=="barrel_side":
        bands=rows(3,4,11,12)
        grain=blur(noise,8,(0,))
        recess(cols(1,5,9,13)&~bands&(tone<.7),.12)
        # Dark desaturated metal hoops are actual bands; not metalize dark wood.
        band= bands & ((r-b)<28)
        coat(band,.55,.04,.08,.88)
    elif name=="barrel_top":
        d=np.maximum(abs(x-7.5),abs(y-7.5))
        # Circular inset lid outlined by dark pixels; corners do not become new
        # geometry. Neutral-grey handle pixels are limited to the actual grip.
        border_dark=(d>=4.5)&(d<=6.5)&(tone<.45)
        recess(border_dark,.19)
        handle=box(3,7,4,8)&(np.ptp(rgb,axis=-1)<=4)
        coat(handle,.5,.06,.10,.85)
    elif name=="barrel_top_open":
        d=((x-7.5)**2+(y-7.5)**2)
        recess((d<34)&(tone<.33),.30)
    elif name.startswith("bee_nest"):
        # Paper/wax nest laminations. Horizontal sheets on sides, square
        # concentric outlines on end faces. Honey and nest entrance differ.
        rough[:]=.85-.10*tone;pore[:]=.64
        if name.endswith(("_top","_bottom")):
            candidates=border(0,0,15,15)|border(3,3,12,12)|border(6,6,9,9)
        else:candidates=rows(3,7,11,15)
        recess(candidates&(tone<.55),.13)
        if "front" in name:
            entry=(box(10,4,14,6)|box(1,12,5,14))&(tone<.4)
            recess(entry,.19)
        if name.endswith("_honey"):
            honey=(r>225)&(g>130)&(b<145)&(r-g>15)
            coat(honey,.34,.10,.035)
    elif name.startswith("beehive_front"):
        recess((rows(3,4,5,9,11,15)|cols(0,15))&(tone<.50),.12)
        recess(box(6,10,9,10)&(tone<.4),.16)
        if name.endswith("_honey"):
            coat((r>215)&(g>100)&(b<65),.34,.1,.04)
    elif name in ("bookshelf","chiseled_bookshelf_empty","chiseled_bookshelf_occupied"):
        shelf=rows(0,7,8,15)|cols(0,15)
        bays=~shelf
        if name.endswith("_empty"):
            recess(bays,.19)
        else:
            # Books are material panels, not holes. Color variation affects
            # roughness only; a shallow dark boundary is confined to their bays.
            coat(bays,.82,.55,-.06)
            shelf_gap=bays&(tone<.13)
            recess(shelf_gap,.07)
        detailmask[bays]=0
    elif name.startswith("cartography_table"):
        # Dark oak panels carry their original brown palette. Map paper/tools
        # are outside that palette; no inferred conductor (paper/ink).
        wood=(r<=130)&(g<=85)&(b<=40)&(r>g)&(g>b)
        if name.endswith("side3"):
            recess((cols(0,4,8,12)|rows(15))&wood&(tone<.45),.13)
            grain=blur(noise,8,(0,))
        elif name.endswith(("side1","side2")):
            recess((cols(0,15)|rows(7,15))&wood&(tone<.50),.11)
        else:
            recess((cols(0,15)|rows(0,15))&wood&(tone<.50),.07)
        coat(~wood,.82,.55,.035)
    elif name.startswith("crafting_table"):
        if name.endswith("_top"):
            # Inlaid 3x3 work grid has a dark slot boundary.
            candidates=border(3,3,12,12)|(rows(6,9)&box(3,3,12,12))|(cols(6,9)&box(3,3,12,12))
            recess(candidates&(tone<.68),.13)
        else:
            recess((rows(3,7,11,15)|cols(0,15))&(tone<.43),.12)
            # Small neutral gray tool heads (not black recesses).
            tool=(np.ptp(rgb,axis=-1)<=8)&(luma>90)
            coat(tool,.48,.05,.055,.85)
    elif name.startswith("fletching_table"):
        # Recognize clean beige wood and isolate painted diagrams/implements
        # without attributing metal reflectance to the printed symbols.
        wood=(r>145)&(g>120)&(b>80)&(r-g>=12)&(g-b>35)
        if not name.endswith("_top"):
            recess((rows(7)|cols(0,4,8,12))&wood&(tone<.55),.10)
        coat(~wood,.8,.5,.01)
    elif name.startswith("lectern"):
        # Preserve carved panel steps; lectern fronts/sides contain UV regions
        # for the multiple existing cuboids, so avoid fake overall frame.
        if name.endswith("_base"):
            candidates=rows(3,7,11,15)
        elif name.endswith("_top"):
            candidates=border(1,2,14,13)
        elif name.endswith("_front"):
            candidates=rows(5,7,14)|cols(7)
        else:
            candidates=rows(1,2,7)
        recess(candidates&(tone<.5),.12)
    elif name.startswith("loom"):
        if name.endswith("_bottom"): candidates=~border(0,0,15,15)&rows(1,4,7,10,13)
        elif name.endswith("_side"): candidates=~border(0,0,15,15)&rows(1,9)
        elif name.endswith("_front"): candidates=box(1,9,14,13)&rows(9,11,13)
        else: candidates=box(1,1,14,11)&(x%2==1)
        recess(candidates&(tone<.48),.11)
        # Pale grey-brown thread fibers are nonconductive and markedly rough.
        thread=(r-g<30)&(g-b<30)&(luma>80)
        if name.endswith(("_front","_top")):
            coat(thread,.90,.76,.015)
    elif name in ("note_block","jukebox_side"):
        field=box(2,2,13,13)
        woven=field&((x+y)%2==0)&(tone<.45)
        recess(woven,.065)
        recess(border(0,0,15,15)&(tone<.35),.13)
    elif name=="jukebox_top":
        recess(box(7,3,8,12)&(tone<.45),.22)
        recess(border(0,0,15,15)&(tone<.35),.10)
    elif name.startswith("muddy_mangrove"):
        # Warm root palette versus cool grey mud; no universal luminance map.
        root=(r-g>8)&(g-b>8)
        rough[:]=.93;pore[:]=.88
        coat(root,.77,.68,.12)
        detailmask[:]=.30
        grain=blur(noise,8,(0,)) if name.endswith("_side") else fine
    else:
        grain=blur(noise,8,(0,))
        # Actual opaque wooden door halves, with distinct carved designs.
        # This module never treats fully transparent holes as relief. The
        # model/atlas layer contract decides runtime eligibility separately.
        if name.startswith("oak_"):
            candidates=border(2,3,7,7)|border(8,3,13,7)|border(2,9,7,13)|border(8,9,13,13)
        elif name.startswith("birch_"):
            candidates=border(2,2,13,15) if not name.endswith("_trapdoor") else border(2,2,13,13)
        elif name.startswith("bamboo_"):
            candidates=border(3,2,12,13)|cols(5,10)
        elif name.startswith("crimson_"):
            candidates=rows(4,9,10)|cols(4,10)
        elif name.startswith("dark_oak_"):
            candidates=cols(2,8,14)|rows(2,13)
            if name.endswith("_trapdoor"): candidates=cols(1,8,14)|rows(1,6,9,14)
        elif name.startswith("jungle_"):
            candidates=cols(5,10)|rows(11)
        elif name.startswith("mangrove_"):
            candidates=cols(2,4,11,14)|rows(2,14)
        elif name.startswith("pale_oak_"):
            candidates=cols(3,12)|rows(4,5,10,11,12)
        elif name.startswith("poplar_"):
            candidates=cols(3,8,13)|rows(12,15)
        elif name.startswith("spruce_"):
            candidates=cols(3,6,9,12,15)|rows(4,10,12,15)
        else: # warped panel follows its irregular carved strips
            candidates=cols(3,6,9,12)|rows(3,7,11,15)
        recess(candidates&(tone<.43),.12)
    detail=.007*grain*up(detailmask)
    dx,dy,cavity=relief(up(h),detail,1.)
    norm=np.sqrt(1+dx*dx+dy*dy)
    out=[.5+.5*dx/norm,.5+.5*dy/norm,
         np.clip(up(pore),0,1),np.clip(up(rough)+.008*fine,.1,.99)**2,
         up(metal),np.maximum(.73,1-.8*cavity)]
    return np.rint(255*np.stack(out,axis=-1)).astype(np.uint8)
