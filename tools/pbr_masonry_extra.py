"""Additional strictly static, opaque masonry auxiliary texture candidates.

No RGB/albedo data is exported. Structural fields use the native 16x16
lattice; glaze decor is pigment, not engraved relief. Runtime POM is not
enabled by this module.
"""
import hashlib
import numpy as np

COLORS = ("white orange magenta light_blue yellow lime pink gray light_gray cyan "
          "purple blue brown green red black").split()
GLAZED = [c + "_glazed_terracotta" for c in COLORS]
CHISELED = """chiseled_deepslate chiseled_nether_bricks chiseled_polished_blackstone
chiseled_quartz_block chiseled_quartz_block_top chiseled_red_sandstone
chiseled_sandstone chiseled_stone_bricks chiseled_tuff chiseled_tuff_top
chiseled_tuff_bricks chiseled_tuff_bricks_top chiseled_cinnabar
chiseled_sulfur chiseled_resin_bricks""".split()
BRICKS = ["cinnabar_bricks", "sulfur_bricks", "resin_bricks"]
ROCK = ["calcite", "dripstone_block", "netherrack", "bedrock", "dark_prismarine",
        "cinnabar", "sulfur", "packed_mud"]
POLISHED = ["polished_cinnabar", "polished_sulfur"]
RESIN = ["resin_block"]
NAMES = tuple(GLAZED + CHISELED + BRICKS + ROCK + POLISHED + RESIN)
# Candidate for later distance/angle-limited opaque POM. Explicitly exclude
# decorated glaze, mud grains, mineral sparkle, crystal/gloss, complex forged
# ornament and other patterns whose color is not reliable evidence of height.
POM_NAMES = tuple(BRICKS + ["chiseled_stone_bricks", "chiseled_tuff",
                            "chiseled_tuff_bricks", "chiseled_deepslate"])


def _up(a):
    return np.broadcast_to(a, (16,16)).repeat(4, 0).repeat(4, 1)


def _native_contrast(tone):
    neighbors = [np.roll(tone, n, a) for a in (0,1) for n in (-1,1)]
    mean = sum(neighbors) / 4.
    dark = tone < .28
    rim = dark & (tone < mean - .055)
    pale = (tone > .70) & (tone > mean + .055)
    return dark, rim, pale


def bake(name, src, *, return_height=False):
    if name not in NAMES:
        raise ValueError(f"{name}: no static masonry-extra recipe")
    src = np.asarray(src)
    if src.shape != (16, 16, 4) or src.dtype != np.uint8 or np.any(src[...,3] != 255):
        raise ValueError(f"{name}: expected opaque 16x16 RGBA8")
    if return_height and name not in POM_NAMES:
        raise ValueError(f"{name}: no qualified authored-height candidate")
    rgb = src[..., :3].astype(float)
    lum = rgb @ np.array([.2126,.7152,.0722])
    lo, hi = np.percentile(lum, [2,98])
    tone = np.clip((lum-lo)/max(hi-lo, 1.),0,1)
    dark, rim, pale = _native_contrast(tone)
    y, x = np.indices((16,16))
    h = np.zeros((16,16)); metal = 0.; micro_amp = .001
    if name in GLAZED:
        # Ceramic pigments remain flat and opaque. Bright color is not a bump.
        rough = .35 + .018 * rim
        pore = .06
        micro_amp = .0014
    elif name in CHISELED:
        # Carved glyph recesses are dark regions in the original face, not
        # a synthetic repeat pattern. Broad light fields remain flat.
        carved = dark & ((np.roll(dark,1,0)|np.roll(dark,-1,0))
                         | (np.roll(dark,1,1)|np.roll(dark,-1,1)))
        recess = carved | rim
        depth = .13 if ("quartz" in name or "sandstone" in name) else .22
        h = -depth * recess - .035*(rim & carved)
        rough = (.62 if "quartz" not in name else .39) + .16*recess
        pore = (.38 if "quartz" not in name else .10) + .26*recess
        if "resin" in name:
            rough, pore = .49 + .17*recess, .19 + .11*recess
    elif name in BRICKS:
        # Only original pigment-cell seams lower the courses. Don't invent
        # a staggered layout for unfamiliar native brick textures.
        horiz = dark & (np.roll(dark,1,1) | np.roll(dark,-1,1))
        vert = dark & (np.roll(dark,1,0) | np.roll(dark,-1,0))
        seam = horiz | vert
        h = .34*(~seam) - .041*(rim & seam)
        rough, pore = .69+.22*seam, .42+.36*seam
        if name == "resin_bricks":
            rough, pore = .52+.26*seam, .16+.20*seam
    elif name in POLISHED:
        h = -.022*rim
        rough, pore = .52+.085*rim, .17+.10*rim
    elif name in RESIN:
        h = -.06*rim + .018*pale
        rough, pore = .48+.09*rim, .18+.16*rim
        micro_amp = .0015
    else:
        # Small mineral islands: planar faces on grid, shallow recesses.
        depth = .15 if name in ("dripstone_block","netherrack","bedrock") else .085
        h = -.7*depth*rim + .3*depth*pale
        rough, pore = .84+.08*rim-.07*pale, .56+.17*rim
        if name == "packed_mud":
            rough,pore = .91+.06*rim, .80+.10*rim
            micro_amp=.0016
        elif name == "dark_prismarine":
            rough,pore = .64+.12*rim, .42+.15*rim
        elif name == "calcite":
            rough,pore = .75+.10*rim, .34+.11*rim
    structural = _up(h)
    if return_height:
        return structural
    seed=int.from_bytes(hashlib.sha256(name.encode("ascii")).digest()[:4],"big")
    micro=np.random.default_rng(seed).uniform(-1,1,(64,64))*micro_amp
    dx,dy=[2.1*(np.roll(structural,1,a)-np.roll(structural,-1,a))+
           2*(np.roll(micro,1,a)-np.roll(micro,-1,a)) for a in (1,0)]
    norm=np.sqrt(1+dx*dx+dy*dy)
    cavity=np.maximum(0,np.maximum.reduce([np.roll(structural,n,a)-structural
                                          for a in (0,1) for n in (-1,1)]))
    ao = np.maximum(.67, 1-.9*cavity)
    return np.rint(255*np.stack([.5+.5*dx/norm, .5+.5*dy/norm,
        _up(np.clip(pore,0,1)), _up(np.clip(rough,.08,1))**2,
        _up(metal), ao],axis=-1)).astype(np.uint8)
