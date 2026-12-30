"""Static metal, oxidation, ore and gem maps; source-palette material masks.

The source 16x16 RGBA is never altered. Geometry is authored on source texels;
only the one-sample lip at an existing region boundary tilts the normal.
No emission or extra height channel is generated. Bake returns VGP1 XY tangent
normal, porosity, squared perceptual roughness, metallic, AO as uint8 H W 6.
"""
import hashlib

import numpy as np

NAMES = """copper_block exposed_copper weathered_copper cut_copper
exposed_cut_copper weathered_cut_copper oxidized_cut_copper chiseled_copper
exposed_chiseled_copper weathered_chiseled_copper oxidized_chiseled_copper
iron_ore deepslate_iron_ore gold_ore deepslate_gold_ore
copper_ore deepslate_copper_ore nether_gold_ore nether_quartz_ore
coal_ore deepslate_coal_ore lapis_ore deepslate_lapis_ore
redstone_ore deepslate_redstone_ore emerald_ore deepslate_emerald_ore
deepslate_diamond_ore raw_iron_block raw_gold_block raw_copper_block
netherite_block diamond_block emerald_block lapis_block coal_block redstone_block
amethyst_block budding_amethyst""".split()


def _ramp(a, low, high):
    return np.clip((a-low)/(high-low), 0, 1)


def _up(a):
    return np.broadcast_to(a, (16, 16)).repeat(4, axis=0).repeat(4, axis=1)


def _blur(a, axes=(0, 1), passes=1):
    for _ in range(passes):
        for axis in axes:
            a = (np.roll(a, 1, axis)+2*a+np.roll(a, -1, axis))/4
    return a


def _encode(height, rough, metal, pore, grain, detail_scale, rough_jitter):
    # The unchanged center two samples of a source texel stay planar. A single
    # auxiliary sample at each side receives a slope, periodic at tile edges.
    h = _up(height)
    fine = _blur(grain, passes=1)*detail_scale
    dx = 2.9*(np.roll(h, 1, 1)-np.roll(h, -1, 1))
    dy = 2.9*(np.roll(h, 1, 0)-np.roll(h, -1, 0))
    dx += 2*(np.roll(fine, 1, 1)-np.roll(fine, -1, 1))
    dy += 2*(np.roll(fine, 1, 0)-np.roll(fine, -1, 0))
    inv = 1/np.sqrt(1+dx*dx+dy*dy)
    nearby = sum(np.roll(h, step, axis) for axis in (0, 1) for step in (-4, 4))/4
    cavity = np.maximum(0, nearby-h)
    # No dark outer border: AO follows actual recessed texels, not tile edges.
    ao = np.maximum(.65, 1-.72*cavity)
    channels = np.stack([.5+.5*dx*inv, .5+.5*dy*inv, _up(pore),
                         np.clip(_up(rough)+rough_jitter*grain, .08, 1)**2,
                         _up(metal), ao], axis=-1)
    return np.rint(255*np.clip(channels, 0, 1)).astype(np.uint8)


def bake(name, src):
    if name not in NAMES:
        raise ValueError(name)
    if src.shape != (16,16,4) or not np.all(src[:, :, 3] == 255):
        raise ValueError(f"{name}: expected opaque static vanilla 16x16 RGBA")
    r, g, b, _ = src.astype(float).transpose(2, 0, 1)
    lum = .2126*r+.7152*g+.0722*b
    tone = _ramp(lum, np.min(lum), max(np.min(lum)+1, np.max(lum)))
    y, x = np.indices((16, 16))
    # Deterministic, tile-periodic subtexel variation. Scratches on metal are
    # elongated, never independent unbounded noise or new facade decorations.
    rng = np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:4], 'big'))
    dust = rng.standard_normal((64, 64))
    grain = _blur(dust, passes=2)*2.2
    metal = np.zeros_like(lum)
    detail, jitter = .006, .018

    if name.endswith('_ore'):
        host = name.removeprefix('deepslate_').removeprefix('nether_')
        if host == 'iron_ore':
            inclusion = (r-g >= 15) & (g-b >= 12)
            # Weathered ore is primarily mineral/oxide; only bright exposed
            # grains receive metallic response, never neutral host rock.
            metal = .85*(inclusion & (r >= 210))
            crystal_rough, crystal_pore = .44, .12
        elif host == 'gold_ore':
            inclusion = (r-g >= 25) & (g-b >= 26) | ((r>=245)&(g>=225)&(b<205))
            metal = inclusion.astype(float)
            crystal_rough, crystal_pore = .27, .015
        elif host == 'copper_ore':
            bare = (r-g >= 45) & (g-b >= 15)
            oxide = ((g-r >= 12)&(g-b >= 10)) | ((g-b >= 25)&(abs(r-g)<8))
            inclusion = bare | oxide
            metal = bare.astype(float)
            crystal_rough, crystal_pore = np.where(bare,.34,.72), np.where(bare,.02,.46)
        elif host == 'quartz_ore':
            inclusion = (r-g<65)&(g-b<27)&(g>75)&(b>65)
            crystal_rough, crystal_pore = .34, .05
        elif host == 'coal_ore':
            inclusion = ((r==g)&(r==b)&(r<58)) | ((g-r>=2)&(r-b>=2))
            crystal_rough, crystal_pore = .73, .31
        elif host == 'lapis_ore':
            inclusion = (b-r>45)&(b-g>30)
            crystal_rough, crystal_pore = .43, .08
        elif host == 'redstone_ore':
            inclusion = (r-g>=25)&(r-b>=25)
            crystal_rough, crystal_pore = .36, .08
        elif host == 'emerald_ore':
            inclusion = (g-r>=19)&(g-b>=10)
            crystal_rough, crystal_pore = .22, .025
        elif host == 'diamond_ore':
            inclusion = (g-r>=14)&(b-r>=14)
            crystal_rough, crystal_pore = .20, .02
        else:
            raise ValueError(name)
        # Dark host texels are low stone, bright stone higher; distinct
        # crystalline grains sit proud. Faceting follows the exact mask.
        # Avoid scaling host by global ore brightness.
        host_tone = _ramp(lum, 45 if name.startswith('deepslate') else 85,
                          125 if name.startswith('deepslate') else 165)
        h = np.where(inclusion, .32 + .08*tone, .07*host_tone)
        rough = np.where(inclusion, crystal_rough,
                         .86-.09*host_tone)
        pore = np.where(inclusion, crystal_pore, .62-.13*host_tone)
        detail = .004

    elif name.startswith('raw_'):
        # Raw blocks are irregular nugget bundles, not brushed pure-metal slabs.
        if name == 'raw_copper_block':
            bare = r-g>=34
            metal = bare.astype(float)
            rough = np.where(bare, .42-.07*tone, .76-.07*tone)
            pore = np.where(bare, .035, .43)
            h = .23*tone + .07*bare
        elif name == 'raw_gold_block':
            exposed = r>205
            metal = np.where(exposed, 1., .55)
            rough = .56-.27*tone
            pore = .10-.075*tone
            h = .27*tone
        else:
            exposed = r>170
            metal = .85*exposed
            rough = .73-.28*tone
            pore = .25-.20*tone
            h = .27*tone
        detail = .007

    elif name=='netherite_block':
        # Refractory alloy: dark, muted sheet inset rather than mirror gloss.
        rim = np.minimum.reduce((x, y, 15-x, 15-y))<2
        h = np.where(rim, -.10, 0.) + .018*tone
        rough = .43+.10*rim-.09*tone
        metal, pore = 1., .02
        detail = .004

    elif 'copper' in name:
        # Colors identify patina exactly on the source grid. No color-to-height
        # global gradient; surface shape from panel/chiseled source pattern.
        if name.startswith('oxidized'):
            bare = np.zeros_like(lum,dtype=bool)
        elif name.startswith('weathered'):
            bare = r-g>=18
        elif name.startswith('exposed'):
            bare = r-g>=28
        else:
            bare = np.ones_like(lum,dtype=bool)
        metal = bare.astype(float)
        oxide = ~bare
        h = -.045*oxide
        if 'cut_' in name:
            # 2x2 panels: original two opposite edge shades frame each panel.
            joint = (x%8==7)|(y%8==7)
            h = h-.11*joint
        elif 'chiseled_' in name:
            # The inset is already drawn in source: avoid a synthetic center
            # emboss, use local darkness inside the actual ornamental motif.
            motif = (tone<.32)
            h = h-.12*motif
        else:
            joint = (x==15)|(y==15)
            h = h-.055*joint
        rough = np.where(bare, .33-.08*tone, .72+.09*(1-tone))
        pore = np.where(bare, .015, .43+.12*(1-tone))
        grain = _blur(dust, axes=(1,), passes=16)*2
        detail, jitter = .004, .014

    else:
        if name in ('diamond_block', 'emerald_block', 'redstone_block'):
            # All gems, including magical redstone, remain dielectric. Preserve
            # existing texel facet steps and bevel lines, not colored metal.
            amplitude = .12 if name != 'redstone_block' else .17
            h = amplitude*tone
            rough = .27-.10*tone if name!='redstone_block' else .47-.14*tone
            pore = .018 if name!='redstone_block' else .09
        elif name in ('amethyst_block', 'budding_amethyst'):
            h = .23*tone
            rough = .48-.27*tone
            pore = .12-.08*tone
        elif name == 'lapis_block':
            h = .09*tone
            rough, pore = .48-.11*tone, .16
        elif name == 'coal_block':
            h = .15*tone
            rough, pore = .83-.21*tone, .36
        else:
            raise ValueError(name)
        detail = .004
    return _encode(h, rough, metal, pore, grain, detail, jitter)
