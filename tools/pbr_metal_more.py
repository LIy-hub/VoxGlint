"""Offline authored region maps for opaque static machine textures.

Recipes preserve the original pixel topology and leave emission to the live
rendering path. Unknown composite materials deliberately use dielectric
responses instead of treating a complete machine as metal.
"""
import hashlib
import numpy as np
from pbr_metals import _blur, _encode, _ramp

NAMES = """observer_back observer_front observer_side observer_top
piston_bottom piston_inner piston_side
crafter_bottom crafter_east crafter_north crafter_south crafter_top crafter_west
dispenser_front dispenser_front_vertical dropper_front dropper_front_vertical
brewing_stand_base stonecutter_top
smithing_table_front smithing_table_side smithing_table_top smithing_table_bottom
smoker_bottom smoker_front smoker_side smoker_top""".split()

def _connected(mask):
    return mask & (np.roll(mask, 1, 0) | np.roll(mask, -1, 0) |
                   np.roll(mask, 1, 1) | np.roll(mask, -1, 1))

def bake(name, src):
    if name not in NAMES:
        raise ValueError(name)
    if src.shape != (16,16,4) or not np.all(src[:,:,3] == 255):
        raise ValueError(f"{name}: opaque static vanilla 16x16 RGBA required")
    r,g,b = src.astype(float)[:,:,:3].transpose(2,0,1)
    lum = .2126*r+.7152*g+.0722*b
    tone = _ramp(lum, lum.min(), max(lum.max(),lum.min()+1))
    y,x = np.indices((16,16))
    neutral = (np.maximum.reduce((r,g,b))-np.minimum.reduce((r,g,b)))<=8
    wood = (r-g>=13)&(g-b>=12)
    # Discrete, source-registered, shallow planes. Grain remains subordinate.
    seed = int.from_bytes(hashlib.sha256(name.encode()).digest()[:4],'big')
    rng = np.random.default_rng(seed)
    dust = rng.standard_normal((64,64))
    grain = _blur(dust,passes=2)*2
    detail,jitter=.004,.017
    metal = np.zeros_like(lum)
    if name.startswith('observer'):
        # Cobble body, bright stone/quartz face insert, dark sensor hole and
        # redstone contact on idle back. No artificial emitter or metallic stone.
        opening = neutral&(lum<15)
        contact = (r-g>=20)&(r-b>=20)
        outer = _connected(tone<.23)&~contact
        plate = neutral&(lum>=150)
        h = .075*plate-.06*outer-.14*opening+.045*contact
        rough = np.where(plate,.54,np.where(contact,.48,.83-.08*tone))
        rough = np.where(opening,.93,rough)
        pore = np.where(plate,.22,np.where(contact,.08,.48))
    elif name.startswith('piston'):
        # Upper side has a narrow silver clamp against wood, lower gray is stone;
        # inner silver four-sided ring is separate from the dark socket.
        rim = np.zeros_like(neutral)
        if name=='piston_side':
            rim = neutral & (y<4) & (lum>=110)
            wood &= (y<4)
        else:
            wood &= False
            if name=='piston_inner':
                rim = neutral & (lum>=155) & (x>=3)&(x<=12)&(y>=3)&(y<=12)
        opening = (name=='piston_inner') & (x>=6)&(x<=9)&(y>=6)&(y<=9)&(lum<60)
        recess = _connected(tone<.22)&~wood&~rim
        h = .085*rim+.05*wood-.06*recess-.10*opening
        rough = np.where(rim,.40,np.where(wood,.70,.86-.10*tone))
        pore = np.where(rim,.035,np.where(wood,.43,.55))
        metal = rim.astype(float)
    elif name.startswith('crafter'):
        # Iron-framed automatic crafting table. Dark/red contact grid and
        # brown wooden insertion sliders retain their own dielectric response.
        contact = (r-g>=25)&(r-b>=25)&(g-b<10)
        hollow = ~neutral & ~wood & ~contact
        steel = neutral & (lum>=55)
        dark = _connected(tone<.22) & ~wood
        h = .065*steel + .10*wood - .07*contact -.055*dark -.06*hollow
        rough = np.where(steel,.44+.05*(1-tone),np.where(wood,.70-.07*tone,.73))
        pore = np.where(steel,.025,np.where(wood,.45,.23))
        metal = steel.astype(float)
    elif name.startswith('dispenser') or name.startswith('dropper'):
        # Stone apertures: bright face material is still stone, central holes
        # use local recess only (not metal and no baked diffuse shadow).
        hole = neutral & (lum<=33)
        insert = neutral & (lum>=155)
        recess = _connected(tone<.30)&~hole
        h = .09*insert-.06*recess-.19*hole
        rough=np.where(hole,.96,np.where(insert,.69,.84-.09*tone))
        pore=np.where(insert,.30,.50)
    elif name=='brewing_stand_base':
        # Three small mineral mounting sockets on the opaque base; bottle
        # stand and overlay textures are not covered here.
        socket = _connected(lum>=125)
        dark = _connected(tone<.25)
        h = .055*socket-.05*dark
        rough = np.where(socket,.64,.76)
        pore = .33
    elif name=='stonecutter_top':
        # Wooden corner pads and carved gray trough; actual saw is a separate
        # model texture excluded from this opaque-static family.
        trough = neutral & _connected(lum<=100)
        h = .06*wood-.12*trough
        rough = np.where(wood,.72,.79-.11*tone)
        pore = np.where(wood,.42,.45)
    elif name=='smithing_table_bottom':
        # The 16x16 native bottom depicts a single broad flat wood panel,
        # narrow inset grooves (dark red native palette) and four nearly
        # black 2x2 corner patches. Conservative dielectric treatment keeps
        # the unreadable corner material from becoming speculative hardware.
        groove = (r-g>=15)&(r<58)
        corner = (r<40)&(g<40)&(b<40)
        h = -.105*groove-.035*corner
        rough = np.where(groove,.88,np.where(corner,.81,.71-.07*tone))
        pore = np.where(groove,.56,np.where(corner,.30,.43))
        grain = _blur(dust,axes=(1,),passes=9)*2
        detail = .004
    elif name.startswith('smithing_table'):
        # Rendered blue-gray iron top and plates, dark red wood sides. Rust,
        # handles and timber do not inherit the metal conductor response.
        steel = (b-r>=2)&(b-g>=2)
        if name=='smithing_table_top':
            steel = np.ones_like(steel)
        timber = ~steel
        recess = _connected(tone<.24)
        h = .095*steel - .075*recess
        rough = np.where(steel,.47-.11*tone,.74-.06*tone)
        pore = np.where(steel,.03,.43)
        metal = steel.astype(float)
        detail=.003
    elif name.startswith('smoker'):
        # Stone body and wood bands. Only the distinctly bright firebox rim
        # in the front texture is assigned metal; actual emissive state excluded.
        rim = (name=='smoker_front') & neutral &(lum>=136)
        opening = neutral & (lum<=39)
        recess = _connected(tone<.23)&~wood
        h = .065*wood+.10*rim-.05*recess-.15*opening
        rough=np.where(rim,.47,np.where(wood,.77-.06*tone,.86-.07*tone))
        rough=np.where(opening,.95,rough)
        pore=np.where(rim,.035,np.where(wood,.52,.50))
        metal = rim.astype(float)
    else:
        raise ValueError(name)

    return _encode(h,rough,metal,pore,grain,detail,jitter)
