"""Binary-alpha terrain faces: authored material regions, never alpha-derived relief.

The candidate is separate from the runtime VGP2 to keep existing opaque
material and mip behaviour unchanged. Invisible texels are neutral. All
derivatives and microdetail are masked before packing, not after filtering.
"""
import hashlib
import numpy as np

WOOD = """acacia_door_bottom acacia_door_top acacia_trapdoor bamboo_door_top
bamboo_fence bamboo_fence_gate bamboo_trapdoor cherry_door_bottom cherry_door_top
cherry_trapdoor crimson_trapdoor jungle_door_top jungle_trapdoor ladder
mangrove_trapdoor oak_door_top oak_trapdoor poplar_door_top poplar_trapdoor
scaffolding_bottom scaffolding_side scaffolding_top warped_trapdoor""".split()
IRON = """anvil_top chipped_anvil_top damaged_anvil_top cauldron_bottom cauldron_top
heavy_core hopper_top iron_bars iron_chain iron_door_top iron_trapdoor""".split()
COPPER = [stage+face for stage in ("","exposed_","weathered_","oxidized_")
          for face in ("copper_bars","copper_chain","copper_door_top","copper_grate",
                       "copper_trapdoor","lightning_rod")]
WAX = ["candle"] + [c+"_candle" for c in "white orange magenta light_blue yellow lime pink gray light_gray cyan purple blue brown green red black".split()]
CRYSTAL = ["amethyst_cluster","large_amethyst_bud","medium_amethyst_bud","small_amethyst_bud"]
STONE = """grindstone_pivot grindstone_round grindstone_side stonecutter_side dirt_path_side
""".split() + [family+"_"+direction+"_"+part
              for family in ("pointed_dripstone","sulfur_spike") for direction in ("down","up")
              for part in ("base","frustum","middle","tip","tip_merge")]
ORGANIC = "cake_bottom cake_inner cake_side cake_top composter_compost composter_ready composter_top resin_clump cobweb lily_of_the_valley".split()
MECHANICAL = "activator_rail detector_rail powered_rail rail rail_corner tripwire_hook lever brewing_stand campfire_log".split()
NAMES=tuple(WOOD+IRON+COPPER+WAX+CRYSTAL+STONE+ORGANIC+MECHANICAL)
NEUTRAL=np.array([128,128,0,255,0,255],dtype=np.uint8)


def up(x):
    return np.broadcast_to(x,(16,16)).repeat(4,0).repeat(4,1)


def masked_neighbor(h, mask, axis, step):
    # Cutout sprite boundaries are not assumed to tile; use the center value
    # where the neighbour is absent or beyond the authored tile.
    other=np.roll(h,step,axis); present=np.roll(mask,step,axis).copy()
    edge=[slice(None),slice(None)]
    edge[axis]=slice(None,step) if step>0 else slice(step,None)
    present[tuple(edge)]=False
    return np.where(present,other,h)


def masked_delta(h, mask, axis, step):
    return masked_neighbor(h,mask,axis,step)-masked_neighbor(h,mask,axis,-step)


def bake(name,src):
    if name not in NAMES: raise ValueError(name)
    if src.shape!=(16,16,4) or src.dtype!=np.uint8:
        raise ValueError("native 16x16 RGBA8 required")
    r,g,b,alpha=src.astype(float).transpose(2,0,1)
    opaque=alpha==255
    if not opaque.any() or np.any((alpha!=0)&~opaque):
        raise ValueError("binary alpha required")
    # Ignore hidden RGB entirely. All tone statistics are visible-only.
    r,g,b=(np.where(opaque,v,0) for v in (r,g,b))
    lum=.2126*r+.7152*g+.0722*b
    lo,hi=np.percentile(lum[opaque],(5,95))
    tone=np.clip((lum-lo)/max(hi-lo,1),0,1)
    y,x=np.indices((16,16))
    h=np.zeros((16,16)); rough=np.full_like(h,.72); pore=np.full_like(h,.45)
    metal=np.zeros_like(h); micro=.003
    if name in WOOD:
        # Joinery on original texture lattice. Frame/strut silhouette is not height.
        grain=(tone<.24)&opaque
        joints=((x==1)|(x==14)|(y==1)|(y==14)|(y%4==3))&grain
        h=-.12*joints-.025*grain
        rough=.69+.14*joints-.08*tone
        pore=.53+.21*joints
        if name.startswith("scaffolding") or name.startswith("bamboo"):
            rough-=.035; pore-=.08
    elif name in IRON:
        # Forged and cast surfaces; the heavy core is an unknown mineral,
        # deliberately not made metallic solely because of the name.
        cast=name in ("anvil_top","chipped_anvil_top","damaged_anvil_top","cauldron_bottom","cauldron_top","hopper_top")
        dark=tone<.25
        h=-.09*dark
        metal[:]=0. if name=="heavy_core" else 1.
        rough=(.63 if cast else .43)+.19*dark-.06*tone
        pore[:]=.04 if name!="heavy_core" else .42
    elif name in COPPER:
        # Copper oxide is a dielectric surface layer rather than a new metal.
        oxide=(g>r*.92)&(b>r*.65)
        if name.startswith("oxidized_"): oxide=opaque
        if name.startswith("weathered_"): oxide|=(g>r*.80)&(r-g<28)
        dark=tone<.24
        h=.038*oxide-.06*dark
        metal=np.where(oxide,0.,1.)
        rough=np.where(oxide,.70,.36)+.13*dark
        pore=np.where(oxide,.32,.02)
    elif name in WAX:
        # Wax shaft polished, wick dark and fibrous, no emissive flame.
        wick=(y<3)&(lum<95)&opaque
        top=(y<5)&opaque&~wick
        h=.025*top-.06*wick
        rough=np.where(wick,.91,.48+.13*(1-tone))
        pore=np.where(wick,.75,.09+.06*(1-tone))
        micro=.002
    elif name in CRYSTAL:
        # Crystal facets preserve source pigment lattice. Dielectric.
        face=(tone>.7)&opaque; seam=(tone<.24)&opaque
        h=.085*face-.065*seam
        rough=.23+.30*seam+.05*(1-tone)
        pore=.015+.12*seam
    elif name in STONE:
        dark=tone<.25; bright=tone>.72
        if name=="grindstone_pivot":
            h=-.055*dark; rough=.72-.08*tone; pore=.58
        elif name=="stonecutter_side":
            # Wood-backed slab with gray stone plate, never metal.
            stone=abs(r-g)<20
            h=.045*stone-.07*dark; rough=np.where(stone,.74,.63)+.11*dark; pore=.49+.15*dark
        else:
            h=.045*bright-.08*dark; rough=.82+.12*dark-.1*bright; pore=.57+.19*dark
    elif name in ORGANIC:
        dark=tone<.25; bright=tone>.72
        if name=="cobweb":
            # Silk filaments not carved rock. No silhouette relief.
            h[:]=0.; rough=.74+.18*(1-tone); pore=.30+.3*(1-tone); micro=.002
        elif name=="lily_of_the_valley":
            # White petals and green stem are separate thin dielectric tissues;
            # no exaggerated relief at the transparent flower silhouette.
            petals=(r>180)&(g>180)&(b>180)&opaque
            h=.022*petals-.012*dark
            rough=np.where(petals,.73,.62)+.05*(1-tone)
            pore=np.where(petals,.45,.21)
            micro=.0015
        elif name=="resin_clump":
            h=.025*bright-.025*dark; rough=.45+.15*dark; pore=.06+.09*dark
        elif name.startswith("cake"):
            cream=(r>170)&(g>145)&(b>100)
            h=.055*cream-.055*dark
            rough=np.where(cream,.56,.83)+.09*dark; pore=np.where(cream,.21,.65)
        else:
            h=.065*bright-.07*dark; rough=.87+.08*dark; pore=.67+.2*dark
    else:
        dark=tone<.25
        # Native gray rails/hardware versus brown wooden sleepers, redstone
        # pigment and the stone base. State emission stays outside this pack.
        steel=(abs(r-g)<21)&(abs(g-b)<24)&(lum>76)
        if name=="campfire_log": steel[:]=False
        h=.045*steel-.07*dark
        metal=steel.astype(float)
        rough=np.where(steel,.44,.75)+.11*dark; pore=np.where(steel,.035,.44+.2*dark)
    # Neutralize outside before computing masked gradient. Fine texture is
    # deterministic and only contributes inside the surface, not its edge.
    mask=up(opaque); h=up(np.where(opaque,h,0))
    noise=np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:8],"big")).uniform(-1,1,(64,64))*micro
    dx=2.2*masked_delta(h,mask,1,1)+2*masked_delta(noise,mask,1,1)
    dy=2.2*masked_delta(h,mask,0,1)+2*masked_delta(noise,mask,0,1)
    length=np.sqrt(1+dx*dx+dy*dy)
    neighbors=[masked_neighbor(h,mask,a,n) for a in (0,1) for n in (-1,1)]
    cavity=np.maximum(0,np.maximum.reduce(neighbors)-h)
    pixels=np.rint(255*np.stack([.5+.5*dx/length,.5+.5*dy/length,
             up(np.clip(pore,0,1)),up(np.clip(rough,.08,1))**2,
             up(metal),np.maximum(.72,1-.9*cavity)],axis=-1)).astype(np.uint8)
    pixels[~mask]=NEUTRAL
    return pixels
