"""Auxiliary PBR only for static vanilla luminaire and signal-state families.

No emission channel is authored. Match and retain the TextureEmission /
TerrainEmission runtime source/color masks and existing external pack priority.
All four copper-bulb states for an oxidation level have identical geometry,
porosity, roughness and metal masks; source RGB changes convey the live light.
"""
import hashlib
from io import BytesIO
from PIL import Image
import numpy as np
from pbr_metals import _blur, _encode

BULB_STAGES=('', 'exposed_', 'weathered_', 'oxidized_')
BULB_STATES=('', '_lit', '_powered', '_lit_powered')
BULBS=tuple(f'{stage}copper_bulb{state}' for stage in BULB_STAGES for state in BULB_STATES)
FROGLIGHTS=tuple(f'{color}_froglight_{face}' for color in ('ochre','verdant','pearlescent') for face in ('side','top'))
LAMPS=('redstone_lamp','redstone_lamp_on')
SIGNAL_PAIRS=('comparator','comparator_on','repeater','repeater_on')
COMPANIONS={'observer_back_on':'observer_back','furnace_front_on':'furnace_front',
            'jack_o_lantern':'carved_pumpkin'}
RAILS=('activator_rail','detector_rail','powered_rail')
CANDLES=('candle',*(c+'_candle' for c in
    "white orange magenta light_blue yellow lime pink gray light_gray cyan purple blue brown green red black".split()))
CUTOUT_COMPANIONS={**{n+'_on':n for n in RAILS},**{n+'_lit':n for n in CANDLES}}
NAMES=(*BULBS,*LAMPS,*FROGLIGHTS,'shroomlight','crying_obsidian',*SIGNAL_PAIRS,*COMPANIONS,*CUTOUT_COMPANIONS)


# Copper bulb native window topology verified by unoxidized lit/off difference.
# Four inner windows have 108 texels; center status indicator has its own mask.
# Frame tint changes with stage and activation but must not alter geometry.
WINDOW_LAYOUT=(
    "................",
    "....XXX..XXX....",
    "....XXX..XXX....",
    "....XXX..XXX....",
    ".XXXXXX..XXXXXX.",
    ".XXXXXX..XXXXXX.",
    ".XXXXXX..XXXXXX.",
    "................",
    "................",
    ".XXXXXX..XXXXXX.",
    ".XXXXXX..XXXXXX.",
    ".XXXXXX..XXXXXX.",
    "....XXX..XXX....",
    "....XXX..XXX....",
    "....XXX..XXX....",
    "................",
)

# Patina boundaries of the exposed, unlit state in the stock texture. Only
# exposed copper-colored FRAME texels are in this mask. Do not derive this
# from lit RGB, which tints large parts of the frame.
EXPOSED_BARE_LAYOUT=(
    "xxxxxxxxxxxxxxxx",
    "xxx....xx.......",
    "x.xx...xx...xx..",
    "x.x....xx...x.x.",
    "x......x........",
    "x......xx.......",
    "x...............",
    "xxxxx....xxxxxx.",
    "xxxx.x...x...xx.",
    "x......xx.......",
    "x......xx.......",
    "x......xx.......",
    "x.xx...xx...xx..",
    "x.x....xx...x...",
    "xx......x...x...",
    "x...............",
)
def _mask(layout,mark):
    return np.array([[c==mark for c in row] for row in layout],dtype=bool)
WINDOWS=_mask(WINDOW_LAYOUT,"X")
EXPOSED_BARE=_mask(EXPOSED_BARE_LAYOUT,"x")
_y,_x=np.indices((16,16))
INDICATOR=(_x>=7)&(_x<=8)&(_y>=7)&(_y<=8)

def _connected(mask):
    return mask & (np.roll(mask,1,0)|np.roll(mask,-1,0)|
                   np.roll(mask,1,1)|np.roll(mask,-1,1))

def _tone(rgb):
    lum=rgb@np.array([.2126,.7152,.0722])
    _, ranks=np.unique(lum,return_inverse=True)
    return ranks.reshape(16,16)/max(1,np.max(ranks))

def _seed(key):
    return np.random.default_rng(int.from_bytes(hashlib.sha256(key.encode()).digest()[:4],'big')).standard_normal((64,64))

def bake(name,src,companion=None):
    if name not in NAMES: raise ValueError(name)
    if name in CUTOUT_COMPANIONS:
        # These state pairs have identical alpha and model UV geometry; preserve
        # exact intrinsic auxiliary bytes, not color-derived active relief.
        from pbr_cutout import bake as bake_cutout
        if companion is None:
            raise ValueError(f"{name}: validated alpha companion required")
        if src.shape != (16,16,4) or src.dtype != np.uint8 or companion.shape != src.shape or companion.dtype != src.dtype:
            raise ValueError(f"{name}: malformed paired source")
        a,b=src[:,:,3],companion[:,:,3]
        if not np.array_equal(a,b) or np.any((a!=0)&(a!=255)):
            raise ValueError(f"{name}: pair changes alpha or is not binary")
        return bake_cutout(CUTOUT_COMPANIONS[name],companion)
    if src.shape!=(16,16,4) or np.any(src[:,:,3]!=255):
        raise ValueError(f"{name}: opaque static vanilla 16x16 RGBA required")
    if name in COMPANIONS:
        if companion is None: raise ValueError(f"{name}: validated off-state companion required")
        if companion.shape != (16,16,4) or np.any(companion[:,:,3]!=255):
            raise ValueError(f"{name}: invalid companion")
        from pbr_metal_more import bake as bake_metal
        from pbr_masonry_more import bake as bake_masonry
        from pbr_building_more import bake as bake_building
        recipes={'observer_back':bake_metal,'furnace_front':bake_masonry,'carved_pumpkin':bake_building}
        off=COMPANIONS[name]
        return recipes[off](off,companion)
    rgb=src[:,:,:3].astype(float)
    r,g,b=rgb.transpose(2,0,1)
    tone=_tone(rgb)
    metal=np.zeros_like(tone)
    detail,jitter=.004,.014
    if name in BULBS:
        stage=next((p for p in BULB_STAGES[1:] if name.startswith(p)), '')
        frame=~(WINDOWS|INDICATOR)
        if not stage: bare=frame
        elif stage=='exposed_': bare=EXPOSED_BARE & frame
        else: bare=np.zeros_like(frame)
        patina=frame&~bare
        # Raised frame and shallow recessed glass pockets. Each source texel
        # has a constant height; only one-sample lips soften actual boundaries.
        h=.075*frame-.050*WINDOWS-.025*INDICATOR-.012*patina
        rough=np.where(WINDOWS,.32,np.where(INDICATOR,.50,np.where(bare,.36,.73)))
        pore=np.where(WINDOWS,.025,np.where(INDICATOR,.09,np.where(bare,.02,.40)))
        metal=bare.astype(float)
        grain=_blur(_seed('copper_bulb'+stage),axes=(1,),passes=10)*2
    elif name in LAMPS:
        # Native dark frame palettes differ across on/off but occupy the
        # exact same positions. Brown insulating lattice and luminous glass
        # are both dielectric. State brightness must never drive relief.
        frame=r<=(49 if name=='redstone_lamp' else 59)
        h=np.where(frame,.075,-.023)
        rough=np.where(frame,.73,.39)
        pore=np.where(frame,.32,.055)
        grain=_blur(_seed('redstone_lamp'),passes=2)*2
    elif name in FROGLIGHTS:
        # All hues share the same native rank topology per face; softly
        # textured organic luminous material, no added faceted metal.
        ribs=_connected(tone<.34)
        h=.035*(tone>=.75)-.050*ribs
        rough=.60-.10*tone
        pore=.26-.09*tone
        face=name.rsplit('_',1)[1]
        grain=_blur(_seed('froglight_'+face),passes=2)*2
        detail=.003
    elif name in SIGNAL_PAIRS:
        # White mineral base, inlaid signal paths are dielectric; actual
        # movable torch geometry is a separate sprite. Comparator arrow has
        # a different pale pigment when off and red tint when on: use native
        # path positions rather than luminosity-derived relief.
        key=name.removesuffix('_on')
        if key=='comparator':
            route=(_y>=11)&(_y<=12)&(_x>=4)&(_x<=11)
            arrow=((_y==6)&(_x==7))|((_y==7)&(_x==8))|((_y==8)&((_x==7)|(_x==9)))|((_y==9)&((_x==6)|(_x==8)))
            route|=arrow
            # Broad pale quartz arrow area remains flat and matte.
        else:
            route=(_y>=5)&(_y<=12)&(_x>=7)&(_x<=8)
        edge=(_x==0)|(_x==15)|(_y==0)|(_y==15)
        # No relief from signal intensity or red painted markings.
        h=-.035*edge
        rough=np.where(route,.57,.70)
        pore=np.where(route,.12,.28)
        grain=_blur(_seed(key),passes=2)*2
        detail=.003
    elif name=='shroomlight':
        # Organic sponge-like fruiting tissue: clustered ridges from native
        # orange pigment partitions, never use light intensity as depth.
        ridge=_connected((r>=250)&(g>=195))
        recess=_connected(g<115)
        h=.055*ridge-.075*recess
        rough=np.where(recess,.72,np.where(ridge,.54,.63))
        pore=np.where(recess,.46,.28)
        grain=_blur(_seed(name),passes=2)*2
    else:
        # Glassy volcanic material surrounding established purple seepage.
        # This is an intrinsic surface partition only, not an emission mask.
        vein=(g<15)&(b>2*r)&(b>=85)
        h=np.where(vein,-.045,.025*(tone>.50))
        rough=np.where(vein,.48,.29+.08*(1-tone))
        pore=np.where(vein,.095,.015)
        grain=_blur(_seed(name),passes=3)*2
    return _encode(h,rough,metal,pore,grain,detail,jitter)


def bake_from_client(jar,name):
    """Validate real paired static source textures, then bake only aux maps.

    The caller still fingerprints the ON sprite's source RGBA. Companion colors
    are transient inputs, not embedded or written; emission path is unaffected.
    """
    def load(n):
        from PIL import Image
        path=f'assets/minecraft/textures/block/{n}.png'
        if path+'.mcmeta' in jar.namelist(): raise ValueError(f"{n}: animation unsupported")
        return np.array(Image.open(BytesIO(jar.read(path))).convert('RGBA'))
    source=load(name)
    if name in CUTOUT_COMPANIONS:
        off=load(CUTOUT_COMPANIONS[name])
        return bake(name,source,off)
    if name in COMPANIONS:
        off=load(COMPANIONS[name])
        if name=='jack_o_lantern':
            # Lit bright cutout must stay within actual unlit carved apertures.
            r,g,b=off[:,:,:3].astype(float).transpose(2,0,1)
            aperture=(r<110)&(g<55)&(r>g*1.2)
            luminous=source[:,:,0]>=250
            if luminous.sum()==0 or np.any(luminous&~aperture):
                raise ValueError("jack_o_lantern paired carved aperture mismatch")
        return bake(name,source,off)
    return bake(name,source)
