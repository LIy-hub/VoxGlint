"""Opaque static mineral and manufactured metal texture candidates for VGP maps.

Only real 16x16 source patterns are used. A one-subtexel bevel follows discrete
source regions; no color replacement, additional emission or global blur.
"""
import hashlib
import numpy as np
from pbr_metals import _ramp, _blur, _encode

NAMES = """ancient_debris_side ancient_debris_top anvil cauldron_inner cauldron_side
hopper_inside hopper_outside gilded_blackstone lodestone_side lodestone_top
reinforced_deepslate_bottom reinforced_deepslate_side reinforced_deepslate_top
iron_door_bottom copper_door_bottom exposed_copper_door_bottom
weathered_copper_door_bottom oxidized_copper_door_bottom
blast_furnace_front blast_furnace_side blast_furnace_top""".split()


def _region(rgb, tone, low):
    # Do not turn isolated dark pigment into geometry; require a contiguous
    # authored source-tone region with at least a neighbor on the original grid.
    dark = tone < low
    return dark & (np.roll(dark, 1, 0) | np.roll(dark, -1, 0) |
                   np.roll(dark, 1, 1) | np.roll(dark, -1, 1))


def bake(name, src):
    if name not in NAMES:
        raise ValueError(name)
    if src.shape != (16, 16, 4) or np.any(src[:, :, 3] != 255):
        raise ValueError(f"{name}: opaque static vanilla 16x16 RGBA required")
    rgb = src.astype(float)[:, :, :3]
    r,g,b = rgb.transpose(2,0,1)
    lum = rgb @ np.array([.2126,.7152,.0722])
    tone = _ramp(lum, lum.min(), max(lum.min()+1,lum.max()))
    y,x = np.indices((16,16))
    rng = np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:4],'big'))
    dust = rng.standard_normal((64,64))
    grain = _blur(dust,passes=2)*2.2
    metal = np.zeros((16,16))
    pore = .4
    detail,jitter=.005,.018
    if name.startswith('ancient_debris'):
        # Ancient debris is not purified alloy. Brown refractory matrix and
        # dense pale exposed banding; avoid converting the entire block to metal.
        band = (r-g < 32) & (lum>96)
        recess = _region(rgb, tone, .26)
        h = .14*band-.07*recess
        rough = np.where(band,.52,.79)-.06*tone
        metal = np.where(band,.18,0)
        pore = np.where(band,.15,.44)
    elif name == 'gilded_blackstone':
        # Orange/yellow inclusions are distinct from both grey and deep
        # brown host. Bright grains metallic, darker inclusion mineral matrix.
        gold = (r>=123)&(r-g>=10)&(g-b>=40)
        inclusion = (r>=65)&(r-g>=22)&(g-b>=20) | gold
        h = .22*inclusion + .08*gold
        metal = gold.astype(float)
        rough = np.where(gold,.28,np.where(inclusion,.60,.87-.12*tone))
        pore = np.where(gold,.015,np.where(inclusion,.22,.55))
    elif name.startswith('reinforced_deepslate'):
        # Bone-like corner bands and bluish brackets are not assumed to be
        # exposed bare metal; the underlying slate remains dielectric.
        reinforcing = ((g-r>=10)&(g-b>=8))
        bracket = (b-r>=15)&(g-r>=12)
        cavity = _region(rgb,tone,.22)
        h=.14*reinforcing+.05*bracket-.08*cavity
        rough=np.where(reinforcing,.55,np.where(bracket,.60,.83))
        pore=np.where(reinforcing,.23,np.where(bracket,.28,.50))
    elif name.startswith('lodestone'):
        # Carved stone spiral/target is a clear native pixel motif. Treat
        # the gray material as polished mineral; magnetism alone is not evidence
        # for a fully metallic surface.
        incision = _region(rgb,tone,.36)
        h=-.13*incision
        rough=np.where(incision,.73,.57-.09*tone)
        pore=np.where(incision,.43,.24)
    elif name.startswith('blast_furnace'):
        # Metallic grill and brighter frame/plate are the only conductive
        # regions on the stone-clad furnace. Black opening remains unmetallic.
        plate=(lum>=132) if name!='blast_furnace_top' else np.zeros_like(tone,dtype=bool)
        opening = lum<30
        h=.085*plate-.16*opening
        rough=np.where(plate,.44,np.where(opening,.91,.83-.10*tone))
        pore=np.where(plate,.025,np.where(opening,.60,.42))
        metal=plate.astype(float)
    elif name.endswith('door_bottom'):
        # Production only registers opaque bottom faces. Native copper handle
        # RGB is identical across oxidation variants; mask separately.
        if name == 'iron_door_bottom':
            bare=np.ones((16,16),dtype=bool)
            handle=(r<80)&(g<80)&(b<80)
        else:
            handle=((r==51)&(g==51)&(b==51))|((r==104)&(g==104)&(b==104))|((r==77)&(g==80)&(b==70))
            if name=='copper_door_bottom':
                bare=~handle
            elif name.startswith('exposed_'):
                bare=(r-g>=28)&~handle
            elif name.startswith('weathered_'):
                bare=(r-g>=18)&~handle
            else:
                bare=np.zeros_like(handle)
        metal=np.where(handle,1.,bare.astype(float))
        recess = _region(rgb,tone,.30)&~handle
        # Handle protrudes relative to panel. Native trim remains narrow.
        h = -.07*recess+.10*handle
        rough=np.where(handle,.45,np.where(bare,.36-.09*tone,.74+.08*(1-tone)))
        pore=np.where(handle,.02,np.where(bare,.02,.43+.09*(1-tone)))
        grain=_blur(dust,axes=(1,),passes=12)*2
        detail=.003
    else:
        # Forged iron geometry: cauldron/hopper inner planes and shaded
        # tube sides correspond to actual static block model replacements.
        # Their very dark texel groups are grooves on metal, not stone.
        metal=np.ones_like(lum)
        seam=_region(rgb,tone,.29)
        h=(-.075 if name.endswith('inside') or name.endswith('inner') else -.10)*seam
        rough=.49+.08*seam-.10*tone
        pore=.035
        grain=_blur(dust,axes=(1,),passes=14)*2
        detail=.004
    return _encode(h,rough,metal,pore,grain,detail,jitter)
