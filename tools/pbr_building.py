"""Static building and soil material maps; no vanilla color pixels are stored.

Family relief is generated independently of dye colors. Source RGB is used only
for semantic inclusion masks in soil, never as a global luminance height map.
"""
from dataclasses import dataclass, replace
import hashlib
import numpy as np

COLORS = tuple("white orange magenta light_blue yellow lime pink gray light_gray cyan purple blue brown green red black".split())
NAMES = tuple([f'{c}_concrete' for c in COLORS if c != 'white']
              + [f'{c}_wool' for c in COLORS]
              + ['terracotta'] + [f'{c}_terracotta' for c in COLORS]
              + 'red_sand clay snow coarse_dirt rooted_dirt gravel'.split())

@dataclass(frozen=True)
class Profile:
    rough: float
    pore: float
    relief_amp: float
    rough_jitter: float

FAMILIES = {'concrete': Profile(.82,.62,.021,.065),
            'wool': Profile(.94,.90,.016,.035),
            'terracotta': Profile(.78,.42,.014,.045)}
# Independent illustrative tuning, not measured physical data. Most dyes retain
# the shared family default until same-condition visual review warrants adjustment.
COLOR_OVERRIDES = {'red_concrete': {'rough':.83}, 'black_concrete': {'rough':.80},
                   'black_wool': {'rough':.96}, 'white_wool': {'pore':.92},
                   'black_terracotta': {'rough':.76}, 'white_terracotta': {'pore':.45}}

def _noise(seed):
    rng = np.random.default_rng(int.from_bytes(hashlib.sha256(seed.encode()).digest()[:4], 'big'))
    return rng.standard_normal((64,64))

def _family_name(n):
    if n == 'terracotta' or n.endswith('_terracotta'): return 'terracotta'
    for suffix in ('concrete','wool'):
        if n.endswith('_'+suffix): return suffix
    return None

def family_profile(name):
    family = _family_name(name)
    return replace(FAMILIES[family], **COLOR_OVERRIDES.get(name, {}))

def _family_fields(family, profile):
    from bake_vanilla_pbr import blur
    dust = _noise(family)
    grain = np.clip(blur(dust, 2)*3,-1,1)
    y,x = np.indices((64,64))
    if family == 'concrete':
        # Local compacted aggregate pores, not world-aligned color noise.
        pit = np.clip((grain-.28)/.72,0,1)
        height = -profile.relief_amp*pit
        detail = .003*grain
        rough = profile.rough+profile.rough_jitter*pit
        pore = profile.pore+.13*pit
    elif family == 'wool':
        # Compressed interleaved strands, modulated by low amplitude fuzzy fiber.
        # Periodic four-sample weave with alternating over-under per 8-sample tile.
        warp = np.cos((x+.5)*np.pi/2)
        weft = np.cos((y+.5)*np.pi/2)
        cross = np.where(((x//4+y//4)%2)==0, warp, weft)
        fibers = np.where(((x//4+y//4)%2)==0, blur(dust,3,(0,)), blur(dust,3,(1,)))
        height = .009*grain
        detail = profile.relief_amp*(.30*cross+.22*fibers)
        rough = profile.rough+profile.rough_jitter*grain
        pore = profile.pore+.045*grain
    else:
        # Dense fired clay: subdued fine pores, no fake structural joints.
        speck = np.clip((grain-.58)/.42,0,1)
        height = -profile.relief_amp*speck
        detail = .0035*grain
        rough = profile.rough+profile.rough_jitter*grain
        pore = profile.pore+.08*speck
    return height,detail,rough,pore,.1

def _natural_fields(name,src):
    from bake_vanilla_pbr import blur, facets
    dust = _noise(name)
    grain = np.clip(blur(dust,2)*3,-1,1)
    clump = np.clip(blur(dust,5)*6,-1,1)
    r,g,b = src[:16].astype(float).transpose(2,0,1)[:3]
    up=lambda m: m.repeat(4,0).repeat(4,1)
    if name == 'red_sand':
        return .026*grain,.008*dust,.94+.025*grain,.94+.03*clump,.1
    if name == 'clay':
        # Fine compacted platelets; weak low-frequency relief.
        return .025*clump,.003*blur(dust,2,(1,)),.86+.04*grain,.60+.08*clump,.1
    if name == 'snow':
        # Low-relief compact granular snow; avoid excessive sparkle or mirror response.
        return .022*clump,.006*dust,.91+.045*grain,.78+.08*grain,.08
    if name == 'coarse_dirt':
        stone=up((np.maximum.reduce([r,g,b])-np.minimum.reduce([r,g,b])) < 18)
        # Gray rock chips stand slightly above the porous soil, localized to original texels.
        return .17*stone+.095*clump,.013*grain,.94-.16*stone+.025*grain,.90-.43*stone,.26
    if name == 'rooted_dirt':
        # Distinguish pink root fibers from orange-brown soil by saturation ratios.
        root=up((b/(r+1)>.59)&(g/(r+1)>.71)&(r>g))
        return .09*root+.075*clump,.013*grain,.92-.13*root+.03*grain,.89-.29*root,.22
    if name == 'gravel':
        # Independent packed aggregate geometry, aligned to one-texel patches.
        cells=facets(clump); chips=np.clip((cells+.1)/.65,0,1)
        return .14*chips+.035*grain,.01*dust,.91-.15*chips+.025*grain,.79-.30*chips,.30
    raise ValueError(name)

def bake(name,src):
    """Return VGP1: normal XY, porosity, linear roughness, metallic, AO.

    Accept only known opaque, nonanimated source textures; runtime albedo remains
    unchanged. All scalar channels stay nonmetallic and non-emissive.
    """
    from bake_vanilla_pbr import facets, relief
    if name not in NAMES: raise ValueError(name)
    if src.shape != (16,16,4) or src.dtype != np.uint8: raise ValueError('expected 16x16 RGBA uint8')
    if not np.all(src[:,:,3]==255): raise ValueError('expected opaque static texture')
    family = _family_name(name)
    if family:
        h,d,r,p,bev = _family_fields(family,family_profile(name))
    else:
        h,d,r,p,bev = _natural_fields(name,src)
    dx,dy,cavity = relief(h,d,bev)
    norm = np.sqrt(1+dx*dx+dy*dy)
    ao=np.clip(1-.95*cavity,.76,1)
    return np.rint(255*np.stack(np.broadcast_arrays(.5+.5*dx/norm,.5+.5*dy/norm,
          np.clip(facets(p),0,1),np.clip(r,.08,1)**2,np.zeros_like(dx),ao),axis=-1)).astype(np.uint8)
