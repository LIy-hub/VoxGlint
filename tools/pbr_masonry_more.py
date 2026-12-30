"""Static 16x16 earth/stone surface candidates beyond the 402-entry library."""
import hashlib
import numpy as np

GRAVEL = tuple(f"suspicious_gravel_{i}" for i in range(4))
SAND = tuple(f"suspicious_sand_{i}" for i in range(4))
STONE = ("enchanting_table_bottom", "stonecutter_bottom")
FURNACE = ("furnace_front", "furnace_side", "furnace_top")
NAMES = GRAVEL + SAND + STONE + FURNACE
POM_NAMES = ()  # Dynamic brushing states and cropped special models: no POM.


def _up(a):
    return np.broadcast_to(a, (16,16)).repeat(4,axis=0).repeat(4,axis=1)


def bake(name, src, *, return_height=False):
    if name not in NAMES:
        raise ValueError(name)
    if return_height:
        raise ValueError(f"{name}: no POM candidate")
    a=np.asarray(src)
    if a.shape!=(16,16,4) or a.dtype!=np.uint8 or np.any(a[...,3]!=255):
        raise ValueError(f"{name}: expected opaque native 16x16 RGBA8")
    lum=a[...,:3].astype(float)@np.array([.2126,.7152,.0722])
    local=sum(np.roll(lum,n,ax) for ax in (0,1) for n in (-1,1))/4
    low=lum < local-10
    high=lum > local+10
    y,x = np.indices((16,16))
    if name in GRAVEL:
        # Fixed luminance thresholds avoid globally changing unaffected
        # pixels as brushed area expands. Native dark rims delimit coarse
        # pebble planes; the central excavated pigments remain modest recess.
        low=lum<104
        high=lum>139
        dark=lum<88
        h=.070*high-.085*low-.04*dark
        rough=.88+.08*low-.07*high
        pore=.60+.18*low-.05*high
        grain=.0015
    elif name in SAND:
        # Loose sand has much shallower facets and more matte porosity.
        low=lum<177
        high=lum>215
        dark=lum<163
        h=.023*high-.035*low-.018*dark
        rough=.92+.035*low-.04*high
        pore=.83+.10*low-.04*high
        grain=.0011
    elif name in FURNACE:
        # Mortared stone housing; only the native front's two dark opening
        # shapes are recessed. They remain opaque here; no emissive mask.
        outer=(x==0)|(x==15)|(y==0)|(y==15)
        h=.040*high-.075*low-.055*outer
        rough=.76+.12*low-.065*high
        pore=.46+.20*low
        grain=.0011
        if name=="furnace_front":
            chamber=(x>=3)&(x<=12)&(((y>=3)&(y<=6))|((y>=11)&(y<=14)))&(lum<75)
            h-=.22*chamber
            rough=np.where(chamber,.94,rough)
            pore=np.where(chamber,.77,pore)
    elif name=="enchanting_table_bottom":
        # Only the bottom obsidian plate, not the cloth, animated book, or
        # gem on side panels. Dark islands sit in shallow glossy obsidian.
        dark=lum<6
        high=lum>38
        h=.035*high-.034*dark
        rough=.31+.12*dark-.055*high
        pore=.018+.024*dark
        grain=.0008
    else:
        # Actual one native pixel dark border; flat inner cut-stone plate.
        border=((x==0)|(x==15)|(y==0)|(y==15)) & (lum < 110)
        h=-.052*border-.008*low
        rough=.68+.12*border+.055*low
        pore=.30+.17*border+.06*low
        grain=.0008
    surface=_up(h)
    # Seed stage-independent grit: brushing should not randomly reshuffle
    # the fine normal field outside changed source material pixels.
    family="suspicious_gravel" if name in GRAVEL else "suspicious_sand" if name in SAND else name
    rng=np.random.default_rng(int.from_bytes(hashlib.sha256(family.encode()).digest()[:4], "big"))
    micro=rng.uniform(-1,1,(64,64))*grain
    dx,dy=[2.0*(np.roll(surface,1,i)-np.roll(surface,-1,i))+
           2.0*(np.roll(micro,1,i)-np.roll(micro,-1,i)) for i in (1,0)]
    norm=np.sqrt(1+dx*dx+dy*dy)
    cavity=np.maximum(0,np.maximum.reduce([np.roll(surface,n,i)-surface
                                         for i in (0,1) for n in (-1,1)]))
    return np.rint(255*np.stack([.5+.5*dx/norm,.5+.5*dy/norm,
        _up(np.clip(pore,0,1)),_up(np.clip(rough,.08,1))**2,
        np.zeros((64,64)),np.maximum(.78,1-.82*cavity)],axis=-1)).astype(np.uint8)
