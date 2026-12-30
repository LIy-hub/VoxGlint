"""Family-specific intrinsic masonry auxiliary maps, from vanilla RGBA only.

The structural field is built on the original 16x16 texel lattice, with a
single auxiliary-sample chamfer at step edges. Colour is never rewritten.
These are material candidates, not validated Minecraft or UE screenshots.
"""
import hashlib

import numpy as np


ROCK = """andesite diorite granite tuff end_stone basalt_side basalt_top
smooth_basalt blackstone blackstone_top cobbled_deepslate mossy_cobblestone""".split()
POLISHED = """polished_andesite polished_diorite polished_granite polished_deepslate
polished_tuff polished_blackstone polished_basalt_side polished_basalt_top
smooth_stone smooth_stone_slab_side""".split()
BRICKS = """mossy_stone_bricks cracked_stone_bricks deepslate_bricks cracked_deepslate_bricks
deepslate_tiles cracked_deepslate_tiles tuff_bricks polished_blackstone_bricks
cracked_polished_blackstone_bricks nether_bricks cracked_nether_bricks red_nether_bricks
end_stone_bricks mud_bricks prismarine_bricks quartz_bricks purpur_block""".split()
SANDSTONE = """sandstone sandstone_bottom sandstone_top cut_sandstone
red_sandstone red_sandstone_bottom red_sandstone_top cut_red_sandstone""".split()
CRYSTALLINE = """quartz_block_bottom quartz_block_side quartz_block_top quartz_pillar_side
quartz_pillar_top purpur_pillar_side purpur_pillar_top""".split()
NAMES = ROCK + POLISHED + BRICKS + SANDSTONE + CRYSTALLINE


def _up(a):
    return np.broadcast_to(a, (16, 16)).repeat(4, 0).repeat(4, 1)


def _clusters(tone, low, high):
    """A mineral field is discrete planes, not continuous luminance relief."""
    return (tone > high), (tone < low)


def _masonry_joints(name, tone, y, x):
    # Candidate mortar positions are carried by the original tile layout.
    if "nether_bricks" in name:
        row = y // 4
        # Explicit column offsets on the four native courses.
        cols = np.array([3, 8, 1, 3])[row]
        joint = ((y % 4 == 3) | ((x == cols) & (tone < .30)))
        # Additional end joints vary with the native pigment pattern.
        joint |= (tone < .24) & ((np.roll(tone, 1, 0) < .30) |
                                 (np.roll(tone, -1, 0) < .30))
    elif "deepslate_tiles" in name:
        # Tile courses are arranged as y=0,5,9,13 with irregular lengths.
        joint = np.isin(y, (0, 5, 9, 13))
        joint |= ((tone < .20) & ((np.roll(tone, 1, 0) < .25) |
                                 (np.roll(tone, -1, 0) < .25)))
    elif name == "prismarine_bricks":
        # Hand-shaped asymmetric seam, not imposed regular horizontal rows.
        dark = tone < .32
        joint = dark & ((np.roll(dark, 1, 0) | np.roll(dark, -1, 0)) |
                        (np.roll(dark, 1, 1) | np.roll(dark, -1, 1)))
    elif name == "purpur_block":
        joint = (y % 8 == 7) | (x % 8 == 7)
    elif name == "quartz_bricks":
        joint = ((y % 8 == 7) | ((y < 8) & (x == 15)) |
                 ((y >= 8) & ((x == 3) | (x == 11))))
    elif name == "mud_bricks":
        joint = ((y % 8 == 7) | (((x - (y // 8)*4) % 8 == 0) & (tone < .45)))
    elif name == "end_stone_bricks":
        # Its broad pale mortar is not entirely the darkest colour.
        joint = ((y % 8 == 7) | (((x + 8*(y//8)) % 16 >= 14) & (tone < .55)))
    else:
        joint = (y % 8 == 7) | ((x + 8*(y//8)) % 16 == 15)
    return joint


def bake(name, src, *, return_height=False):
    """Return (64, 64, 6) uint8: normal XY, pore, linear rough, metal, AO."""
    if name not in NAMES:
        raise ValueError(name)
    if src.shape != (16, 16, 4) or np.any(src[:, :, 3] != 255):
        raise ValueError(f"{name}: opaque 16x16 vanilla RGBA required")

    y, x = np.indices((16, 16))
    rgb = src[:, :, :3].astype(float)
    r, g, b = rgb.transpose(2, 0, 1)
    lum = rgb @ np.array([.2126, .7152, .0722])
    lo, hi = np.percentile(lum, [2, 98])
    tone = np.clip((lum-lo)/max(hi-lo, 1), 0, 1)
    light, dark = _clusters(tone, .27, .73)
    # Distinct mineral tint, e.g. pale plagioclase and warm granite grains.
    chroma = np.maximum.reduce([r, g, b])-np.minimum.reduce([r, g, b])
    moss = (g > r + 8) & (g > b + 8)

    h = np.zeros((16, 16))
    rough, pore, depth = .77, .46, .06
    if name in ROCK:
        if name in ("cobbled_deepslate", "mossy_cobblestone", "blackstone", "blackstone_top"):
            # Isolated islands with native dark rims and rough matrix.
            core = ~dark
            h = .22*core + .06*light
            rough, pore = .92 - .24*core, .75 - .29*core
            depth = .10
            if name == "mossy_cobblestone":
                h += .035*moss
                rough += .06*moss
                pore += .10*moss
        elif name.startswith("basalt") or name == "smooth_basalt":
            # Native column/faceted grains, broad low-amplitude surface.
            h = .09*light - .07*dark
            rough, pore = .76 + .08*dark - .06*light, .35 + .14*dark
            depth = .05
        elif name in ("granite", "diorite", "andesite"):
            h = .04*light - .035*dark + .025*(chroma > np.median(chroma))
            rough, pore = .76 + .10*dark - .08*light, .40 + .15*dark
            depth = .025
        else:
            # Vesicles/ash pits stay recessed; planar pale inclusions remain subtle.
            h = -.11*dark + .035*light
            rough, pore = .84 + .08*dark - .07*light, .64 + .15*dark
            depth = .045
    elif name in POLISHED:
        # Flat polished slabs; only native seams or fluting interrupt the face.
        h = .018*light - .025*dark
        rough, pore, depth = .59 + .08*dark, .24 + .14*dark, .014
        if name == "smooth_stone_slab_side":
            joint = y % 8 == 7
            h -= .23*joint
            rough += .23*joint
            pore += .30*joint
        elif name == "polished_basalt_side":
            # Visible longitudinal bands, no artificial grid around the tile.
            flutes = (x % 4 == 3) & (tone < .50)
            h -= .12*flutes
            rough += .10*flutes
        elif name == "polished_basalt_top":
            rings = np.minimum.reduce([x, y, 15-x, 15-y])
            h -= .09*((rings % 3 == 1) & dark)
        else:
            # The original texture paints the lower/right cut seam.
            recess = ((x == 15) | (y == 15)) & (tone < .48)
            h -= .11*recess
            rough += .10*recess
            pore += .11*recess
    elif name in BRICKS:
        joint = _masonry_joints(name, tone, y, x)
        cracked = "cracked" in name
        # A fracture must be in a dark native cell, off the actual mortar.
        crack = dark & ~joint & cracked
        h = .35*(~joint) - .075*crack + .018*light*(~joint)
        rough, pore, depth = .68 + .23*joint + .11*crack, .41 + .35*joint + .12*crack, .018
        if name == "mud_bricks":
            rough += .10
            pore += .13
        elif name == "mossy_stone_bricks":
            h += .035*moss
            rough += .08*moss
            pore += .09*moss
        elif name.startswith("quartz") or name == "purpur_block":
            rough -= .15*(~joint)
            pore -= .18*(~joint)
    elif name in SANDSTONE:
        loose = not name.endswith("_top") and not name.startswith("cut_")
        h = -.060*dark + .035*light if loose else -.022*dark + .015*light
        rough, pore, depth = .80 + .09*dark, .63 + .13*dark, .026
        if name in ("sandstone", "red_sandstone", "cut_sandstone", "cut_red_sandstone"):
            # Native top band is delineated by a recessed pixel course.
            band = y == 2
            if name.startswith("cut_"):
                band |= (y == 15) & (tone < .50)
                h -= .11*band
                rough -= .08*(~band)
            else:
                h -= .13*band
            pore += .12*band
            rough += .08*band
    else:
        # Near-planar quartz, with exact native flutes or carved/concentric cells.
        rough, pore, depth = .43 + .08*dark, .15 + .09*dark, .008
        h = .012*light - .018*dark
        if name == "quartz_pillar_side":
            # Recesses follow the observed alternating darker native columns.
            groove = np.broadcast_to(np.median(tone, axis=0) < .38, tone.shape)
            h -= .17*groove
            rough += .11*groove
        elif name == "quartz_pillar_top":
            radius = np.minimum.reduce([x, y, 15-x, 15-y])
            h -= .082*((radius % 2 == 1) & (tone < .42))
        elif name == "purpur_pillar_side":
            groove = (x % 4 == 3) | ((y % 4 == 3) & (x > 2) & (x < 12))
            h -= .16*groove
            rough += .12*groove
            pore += .10*groove
        elif name == "purpur_pillar_top":
            radius = np.minimum.reduce([x, y, 15-x, 15-y])
            groove = (radius == 3) | ((radius < 4) & dark)
            h -= .15*groove
            rough += .15*groove
        else:
            rough += .02

    # Piecewise-constant original texel planes. The central derivative touches
    # exactly one 64-grid sample on each side of a joint; no broad smoothing.
    field = _up(h)
    if return_height:
        return field
    rng = np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:4], "big"))
    micro = rng.uniform(-1, 1, (64, 64))*depth*.035
    slopes = [1.10*2*(np.roll(field, 1, a)-np.roll(field, -1, a)) +
              2*(np.roll(micro, 1, a)-np.roll(micro, -1, a)) for a in (1, 0)]
    dx, dy = slopes
    norm = np.sqrt(1+dx*dx+dy*dy)
    # AO at the recessed side of a native step only, not its raised lip.
    cavity = np.maximum(0, np.maximum.reduce(
        [np.roll(field, n, a) - field for a in (0, 1) for n in (-1, 1)]))
    channels = [.5+.5*dx/norm, .5+.5*dy/norm, _up(np.clip(pore, 0, 1)),
                _up(np.clip(rough, .18, 1))**2, np.zeros((64, 64)),
                np.maximum(.66, 1-.86*cavity)]
    return np.rint(255*np.stack(channels, -1)).astype(np.uint8)
