"""Static bamboo and crafted solid timber surfaces.

The 16x16 source defines recognizable bands, seams and open grain. Restrict
structural relief to those masks and keep intervening faces flat. This module
does not infer material properties from all of the pixel colors.
"""
import hashlib
import numpy as np

NAMES = """
bamboo_block bamboo_block_top stripped_bamboo_block stripped_bamboo_block_top
bamboo_planks bamboo_mosaic
barrel_bottom beehive_end beehive_side composter_bottom composter_side
chiseled_bookshelf_side chiseled_bookshelf_top
""".split()


def bake(name, src, *, return_height=False):
    from bake_vanilla_pbr import blur, facets, relief

    if name not in NAMES:
        raise ValueError(name)
    src = np.asarray(src)
    if src.shape != (16,16,4) or src.dtype != np.uint8 or np.any(src[...,3] != 255):
        raise ValueError(f"{name}: expected static opaque RGBA8")
    luma = src[..., :3].astype(float) @ np.array([.2126, .7152, .0722])
    low, high = np.percentile(luma, [2,98])
    t = np.clip((luma-low)/max(1.,high-low), 0, 1)
    y,x = np.indices((16,16))
    def up(a): return np.asarray(a).repeat(4,0).repeat(4,1)
    rng = np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:8], 'big'))
    noise = rng.standard_normal((64,64))
    fine = blur(noise, 2)
    horizontal = blur(noise, 8, (1,))
    vertical = blur(noise, 8, (0,))
    frame = (x==0)|(x==15)|(y==0)|(y==15)
    rough, pore = .66-.08*t, np.full((16,16), .54)
    detail = .007*horizontal
    bevel = 1.
    if name in ("bamboo_block","stripped_bamboo_block"):
        # Original columns are four texels wide. The dark fourth column is
        # the gap between culms; bright bands in each culm mark a growth node.
        stripped = name.startswith("stripped_")
        gap = x%4==3
        row_baseline = np.stack([np.median(t[:,i:i+4], axis=0) for i in range(0,16,4)])
        baseline = row_baseline.reshape(16)[None,:]
        node = (t > baseline + .23) & ~gap
        h = -.24*gap + .065*node
        rough = (.64 if stripped else .73)-.12*t + .17*gap
        pore += .22*gap
        detail = .010*vertical*up(~gap)
    elif name in ("bamboo_block_top","stripped_bamboo_block_top"):
        # A 4x4-cell raster is visible throughout the actual top: ring on the
        # edge, 2x2 hollow interior. No concentric circles drawn over vanilla.
        well = ((x%4)==1)|((x%4)==2)
        well &= ((y%4)==1)|((y%4)==2)
        dark = well & (t < .55)
        h = -.25*dark
        rough = .64-.08*t+.22*dark
        pore += .27*dark
        detail = .004*fine*up(~dark)
    elif name in ("bamboo_planks","bamboo_mosaic"):
        # Bamboo mosaic has an explicit quadrant checker of horizontal and
        # vertical strips; regular bamboo planks remain horizontal everywhere.
        vert = (x//8+y//8)%2==0 if name=="bamboo_mosaic" else np.zeros_like(t,dtype=bool)
        seam = np.where(vert,x%4==3,y%4==3) & (t<.40)
        h = -.32*seam
        rough = .62-.12*t+.21*seam
        pore += .22*seam
        detail = .008*np.where(up(vert),vertical,horizontal)*up(~seam)
    else:
        # Explicitly mapped frame and board joint candidates from source art.
        # A candidate gets a recess only if the source texel is dark relative
        # to its palette; edge wood that is drawn continuous remains level.
        if name == "barrel_bottom":
            candidates = ~frame & (y%4==3)
        elif name == "beehive_end":
            candidates = ~frame & ((y==5)|(y==10))
        elif name == "beehive_side":
            candidates = (y==3)|(y==4)|(y==5)|(y==7)|(y==11)|(y==15)|(x==0)|(x==15)
        elif name == "composter_side":
            candidates = (y%4==0)|(y%4==3)
            candidates &= y!=0
        elif name == "composter_bottom":
            candidates = ~frame & ((x%4==1)|(y==1)|(y==14))
            detail = .008*vertical
        else:
            # Chiseled shelf end faces display two rows of carved wood panels.
            # The drawing, not its luminance alone, selects the frame grid.
            # Top uses the same authored wood pattern with different seams.
            candidates = ~frame & (((y%7)==1)|((y%7)==6)|((x%4)==1)|((x%4)==3))
        seam = candidates & (t<.40)
        h = -.22*seam
        rough += .19*seam
        pore += .18*seam
        detail *= up(~seam)
    if return_height:
        return up(h)
    dx,dy,cavity = relief(up(h),detail,bevel)
    norm = np.sqrt(1+dx*dx+dy*dy)
    channels = [.5+.5*dx/norm,.5+.5*dy/norm,
                np.clip(facets(up(pore)),0,1),
                np.clip(up(rough)+.012*fine,.1,.99)**2,
                np.zeros((64,64)),np.maximum(.74,1-.8*cavity)]
    return np.rint(255*np.stack(channels,axis=-1)).astype(np.uint8)
