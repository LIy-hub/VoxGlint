"""Bake the built-in auxiliary maps from a local vanilla client. Requires numpy and Pillow."""
import argparse
import hashlib
import json
import os
import tempfile
from io import BytesIO
from pathlib import Path
from zipfile import ZipFile

import numpy as np
from PIL import Image

BASE_NAMES = """stone cobblestone deepslate deepslate_top stone_bricks dirt grass_block_top
grass_block_side grass_block_side_overlay sand oak_log oak_log_top oak_planks oak_leaves
bricks white_concrete iron_block gold_block oxidized_copper diamond_ore obsidian ice
glowstone magma""".split()
# Family modules intentionally keep material-specific masks and parameters.
# Existing PBR20 recipes remain unchanged to preserve the exact baseline.
from pbr_container import MAX_ENTRIES, header
from pbr_wood import NAMES as WOOD_NAMES, bake as bake_wood
from pbr_masonry import NAMES as MASONRY_NAMES, bake as bake_masonry
from pbr_metals import NAMES as METAL_NAMES, bake as bake_metals
from pbr_building import NAMES as BUILDING_NAMES, bake as bake_building
from pbr_wood_extra import NAMES as WOOD_EXTRA, bake as bake_wood_extra
from pbr_masonry_extra import NAMES as MASONRY_EXTRA, bake as bake_masonry_extra, POM_NAMES as MASONRY_POM
from pbr_metal_extra import NAMES as METAL_EXTRA, bake as bake_metal_extra
from pbr_building_extra import NAMES as BUILDING_EXTRA, bake as bake_building_extra
from pbr_wood_more import NAMES as WOOD_MORE, bake as bake_wood_more
from pbr_masonry_more import NAMES as MASONRY_MORE, bake as bake_masonry_more
from pbr_metal_more import NAMES as METAL_MORE, bake as bake_metal_more
from pbr_building_more import NAMES as BUILDING_MORE, bake as bake_building_more
FAMILIES = ((WOOD_NAMES, bake_wood), (MASONRY_NAMES, bake_masonry),
            (METAL_NAMES, bake_metals), (BUILDING_NAMES, bake_building),
            (WOOD_EXTRA, bake_wood_extra), (MASONRY_EXTRA, bake_masonry_extra),
            (METAL_EXTRA, bake_metal_extra), (BUILDING_EXTRA, bake_building_extra),
            (WOOD_MORE, bake_wood_more), (MASONRY_MORE, bake_masonry_more),
            (METAL_MORE, bake_metal_more), (BUILDING_MORE, bake_building_more))
NAMES = BASE_NAMES + [name for names, _ in FAMILIES for name in names]
if len(NAMES) > MAX_ENTRIES or len(NAMES) != len(set(NAMES)):
    raise ValueError("PBR material count or duplicate name is invalid")
EXTRA_NAMES = set(WOOD_EXTRA) | set(MASONRY_EXTRA) | set(METAL_EXTRA) | set(BUILDING_EXTRA) | set(WOOD_MORE) | set(MASONRY_MORE) | set(METAL_MORE) | set(BUILDING_MORE)
FAMILY_BAKERS = {name: bake for names, bake in FAMILIES for name in names}
OUTPUT = (Path(__file__).resolve().parents[1] /
          "fabric-bridge/src/main/resources/assets/minecraft_ue_bridge/vanilla.pbr")


def blur(a, passes=1, axes=(0, 1)):
    for _ in range(passes):
        for axis in axes:
            a = (np.roll(a, 1, axis) + 2*a + np.roll(a, -1, axis)) / 4
    return a


def ramp(v, low, high):
    return np.clip((v-low)/(high-low), 0, 1)


def facets(field):
    """One constant value per vanilla texel, in the 64x64 tile layout."""
    cells = field.reshape(16, 4, 16, 4).mean(axis=(1, 3))
    return cells.repeat(4, axis=0).repeat(4, axis=1)


def relief(height, detail, bevel):
    # Take the derivative on the original grid. Differentiating after enlargement
    # would confine slopes to a thin stripe or require rounded, blurred edges.
    cells = facets(height)
    fine = blur(detail, 1)
    # Reserve a single 64-grid sample at either side of a step for a planar
    # chamfer. The factor of four preserves the mean slope of each 4x4 cell.
    slopes = []
    for axis in (1, 0):
        before = np.roll(cells, 4, axis)
        after = np.roll(cells, -4, axis)
        micro = 2 * (np.roll(fine, 1, axis) - np.roll(fine, -1, axis))
        lip = np.roll(cells, 1, axis) - np.roll(cells, -1, axis)
        slope = .87 * ((1-bevel)*(before-after) + 4*bevel*lip)
        slopes.append(slope + micro)
    # Only recessed cells receive cavity AO. Keep it aligned to the same grid.
    cavity = np.maximum(0, sum(np.roll(cells, n, axis) for axis in (0, 1)
                                for n in (-4, 4)) / 4 - cells)
    return slopes[0], slopes[1], cavity


def bake(name, src, *, return_height=False):
    if name in FAMILY_BAKERS:
        if return_height:
            if name not in WOOD_NAMES and name not in MASONRY_NAMES and name not in MASONRY_POM and name not in ("bamboo_planks", "bamboo_mosaic"):
                raise ValueError(f"{name}: no authored-height hook")
            return FAMILY_BAKERS[name](name, src, return_height=True)
        return FAMILY_BAKERS[name](name, src)
    # Coordinates and heights are in vanilla texels. All derivatives wrap at tile edges.
    y, x = (np.indices((64, 64)) + .5) / 4
    edge = np.minimum.reduce([x, y, 16-x, 16-y])
    r, g, b, alpha = src[:16].repeat(4, 0).repeat(4, 1).astype(float).transpose(2, 0, 1)
    lum = .2126*r + .7152*g + .0722*b
    tone = ramp(lum, *np.percentile(lum[alpha > 0], (2, 98)))
    rng = np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:4], 'big'))
    dust = rng.standard_normal(x.shape)
    grain = blur(dust, 3)*4
    pits = ramp(grain, .9, 2)
    metal = np.zeros_like(x)
    pore = .55
    detail = .008*grain
    bevel = .12
    if name == "stone":
        veins = ramp(tone, .35, 0)
        h = .13*tone - .07*veins
        rough = .86 - .19*tone + .11*veins
    elif name == "cobblestone":
        bevel = .15
        core = ramp(lum, 83, 145)
        h = .41*core + .16*blur(core, 10)
        rough, pore = .94-.31*core, .83-.42*core
    elif name.startswith("deepslate"):
        layer = blur(tone, 6, (1,) if name == "deepslate" else (0, 1))
        h = .22*tone + .24*layer - .11*(lum < 50)
        rough, pore = .85-.34*layer, .45
    elif name in ("stone_bricks", "bricks"):
        bevel = .17
        # Stone joints are staggered by eight texels. Red bricks have pale mortar.
        if name == "stone_bricks":
            joint = ((y % 8 >= 7) | ((x + 8*(y//8)) % 16 >= 15)).astype(float)
        else:
            joint = (r-g < 39).astype(float)
        h = (.05*tone + (.62 if name == "stone_bricks" else .48)) * (1-joint)
        rough, pore = .69+.24*joint-.08*tone, .46+.44*joint
    elif name in ("dirt", "grass_block_side"):
        grass = (g > r).astype(float)
        chips = ((abs(r-b) < 25) & (g <= r)).astype(float)
        h = .19*tone + .12*chips + .26*grass
        rough, pore = .95-.21*chips-.13*grass, .94-.35*chips
    elif name in ("grass_block_top", "grass_block_side_overlay", "oak_leaves"):
        leaf = name == "oak_leaves"
        shape = (alpha > 0).astype(float)
        h = shape*(.26*tone + .18)
        rough, pore = (.61-.27*tone if leaf else .84-.22*tone), .19 if leaf else .60
    elif name == "sand":
        h, rough, pore = .12*tone + .025*grain, .94-.12*tone, .95
    elif name == "oak_log":
        fibers = blur(dust, 14, (0,))
        h = .39*tone - .095*(lum < 65)
        detail = .024*fibers
        rough, pore = .94-.29*tone, .9-.34*tone
    elif name == "oak_log_top":
        ring = np.maximum(abs(x-8), abs(y-8))
        h = .16*tone + .075*np.cos(ring*np.pi) - .23*(edge < 1)
        rough, pore = .86-.24*tone, .7
    elif name == "oak_planks":
        bevel = .19
        # Long seams and staggered end grain have different depths.
        joint = (y%4 >= 3).astype(float)
        end = ((x + 8*(y//4)) % 16 >= 15)
        fiber = blur(dust, 10, (1,))
        h = (1-joint)*(.52+.055*tone-.20*end)
        detail = .035*fiber
        rough, pore = .73-.23*tone+.19*joint+.07*fiber, .52+.34*joint
    elif name == "white_concrete":
        h, rough, pore = -.052*pits, .79+.14*pits, .62+.28*pits
        detail = .004*grain
    elif name in ("iron_block", "gold_block"):
        iron = name == "iron_block"
        brush = blur(dust, 25, (1,))
        bevel = ramp(edge, 1.25, 0)
        scratch = ramp(brush, .44, .7)
        h = -.14*bevel - .03*scratch
        detail = .016*brush if iron else .002*grain
        rough = (.33+.24*brush if iron else .16+.05*grain) + .14*bevel + .22*scratch
        metal, pore = 1., 0.
    elif name == "oxidized_copper":
        oxide = ramp(g, 122, 164)
        h = .14*oxide - .08*pits - .16*ramp(edge, 1, 0)
        rough, metal, pore = .56+.26*oxide, .25*(1-oxide), .1+.48*oxide
    elif name == "diamond_ore":
        bevel = .27
        gem = (g-r > 12).astype(float)
        h = .14*tone + .33*gem
        detail *= (1-gem)
        rough, pore = .81-.64*gem, .59*(1-gem)
    elif name == "obsidian":
        h = .30*tone - .08*(lum < 4)
        rough, pore = .19+.24*tone, .015
    elif name == "ice":
        frost = ramp(r, 147, 174)
        h, rough, pore = -.058*frost, .12+.27*frost, 0.
        detail = .001*grain
    elif name == "glowstone":
        crystal = ramp(g, 101, 200)
        h, rough, pore = .51*crystal+.10*tone, .8-.52*crystal, .32-.28*crystal
    elif name == "magma":
        bevel = 0.0  # Animated magma is filtered back to 16x16.
        lava = ramp(r, 119, 200)
        h, rough, pore = .15*tone-.67*lava, .87-.58*lava, .49*(1-lava)
    else:
        raise ValueError(name)

    if return_height:
        return facets(h)
    dx, dy, cavity = relief(h, detail, bevel)
    length = np.sqrt(1+dx**2+dy**2)
    # XY tangent normal, porosity, linear roughness, metallic, AO. Emission stays live.
    channels = [.5+.5*dx/length, .5+.5*dy/length, facets(np.broadcast_to(pore, x.shape)),
                np.clip(facets(rough)+.018*grain, .08, 1)**2, metal, np.maximum(.52, 1-1.05*cavity)]
    return np.rint(255*np.stack(np.broadcast_arrays(*channels), axis=-1)).astype('u1')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("client", type=Path)
    parser.add_argument("--output", type=Path, default=OUTPUT)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with ZipFile(args.client) as jar, tempfile.NamedTemporaryFile(
            mode="wb", prefix=args.output.name + ".", suffix=".tmp",
            dir=args.output.parent, delete=False
        ) as out:
            temporary = Path(out.name)
            out.write(header(len(NAMES)))
            for name in NAMES:
                data = jar.read(f"assets/minecraft/textures/block/{name}.png")
                src = np.array(Image.open(BytesIO(data)).convert("RGBA"))
                expected = (48 if name == "magma" else 16, 16, 4)
                if src.shape != expected:
                    raise ValueError(f"{name}: expected {expected}, got {src.shape}")
                if name in EXTRA_NAMES:
                    metadata_path = f"assets/minecraft/textures/block/{name}.png.mcmeta"
                    if metadata_path in jar.namelist() and "animation" in json.loads(jar.read(metadata_path)):
                        raise ValueError(f"{name}: animated source unsupported")
                    if not np.all(src[..., 3] == 255):
                        raise ValueError(f"{name}: opaque source required")
                src[src[:,:,3] == 0] = 0
                result = bake(name, src)
                if result.shape != (64, 64, 6) or result.dtype != np.uint8:
                    raise ValueError(f"{name}: invalid PBR output")
                out.write(bytes([len(name)]) + name.encode("ascii"))
                out.write(hashlib.sha256(src.tobytes()).digest())
                out.write(result.tobytes())
            out.flush()
            os.fsync(out.fileno())
        os.replace(temporary, args.output)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
