"""Offline auxiliary maps for static machine faces and emissive cutouts.

Model state/frame admission and runtime emission remain orthogonal to these
recipes. A static face is not proof of complete runtime support. Actual model
references and alpha/frame contracts are checked against the source jar.
"""
import hashlib
from io import BytesIO
from PIL import Image
import numpy as np
from pbr_cutout import NEUTRAL, up, masked_delta, masked_neighbor

VAULT=tuple(['vault_bottom','vault_bottom_ominous']+
    ['vault_front_'+s+o for s in ('off','on','ejecting') for o in ('','_ominous')]+
    ['vault_side_'+s+o for s in ('off','on') for o in ('','_ominous')]+
    ['vault_top'+s+o for s in ('','_ejecting') for o in ('','_ominous')])
TRIAL=tuple(['trial_spawner_bottom']+
    ['trial_spawner_side_'+s+o for s in ('inactive','active') for o in ('','_ominous')]+
    ['trial_spawner_top_'+s+o for s in ('inactive','active','ejecting_reward') for o in ('','_ominous')])
ANCHOR=('respawn_anchor_bottom',*(f'respawn_anchor_side{i}' for i in range(5)),
        'respawn_anchor_top_off')
SCULK="""calibrated_sculk_sensor_amethyst calibrated_sculk_sensor_input_side
calibrated_sculk_sensor_top sculk_catalyst_bottom sculk_catalyst_side
sculk_catalyst_top sculk_sensor_bottom sculk_sensor_side sculk_sensor_top
sculk_shrieker_bottom sculk_shrieker_side sculk_shrieker_top""".split()
TORCHES=('torch','soul_torch','copper_torch','redstone_torch','redstone_torch_off')
PLANTS=('cave_vines_lit','cave_vines_plant_lit','glow_lichen','sea_pickle')
NAMES=(*VAULT,*TRIAL,'spawner',*ANCHOR,*SCULK,*TORCHES,*PLANTS)

# Exact intrinsic companion references for matching geometry state pairs. Do not
# share through changed alpha (ominous front different) or changed top aperture.
COMPANIONS={**{f'vault_front_{state}{o}':f'vault_front_off{o}'
    for o in ('','_ominous') for state in ('on','ejecting')},
    **{f'vault_side_on{o}':f'vault_side_off{o}' for o in ('','_ominous')},
    **{f'trial_spawner_side_active{o}':f'trial_spawner_side_inactive{o}' for o in ('','_ominous')},
    **{f'trial_spawner_top_active{o}':f'trial_spawner_top_inactive{o}' for o in ('','_ominous')},
    **{f'respawn_anchor_side{i}':'respawn_anchor_side0' for i in range(1,5)}}

def _validate(name,src):
    if src.shape!=(16,16,4) or src.dtype!=np.uint8:raise ValueError(f"{name}: native 16x16 RGBA8 required")
    a=src[:,:,3]
    if not np.any(a==255) or np.any((a!=0)&(a!=255)):raise ValueError(f"{name}: binary alpha required")

def _pack(h,rough,metal,pore,key,opaque,detail=.003):
    mask=up(opaque); h=up(np.where(opaque,h,0.))
    rng=np.random.default_rng(int.from_bytes(hashlib.sha256(key.encode()).digest()[:8],'big'))
    grain=rng.uniform(-1,1,(64,64))*detail
    dx=2.2*masked_delta(h,mask,1,1)+2*masked_delta(grain,mask,1,1)
    dy=2.2*masked_delta(h,mask,0,1)+2*masked_delta(grain,mask,0,1)
    norm=np.sqrt(1+dx*dx+dy*dy)
    neighbors=[masked_neighbor(h,mask,a,step) for a in (0,1) for step in (-1,1)]
    cavity=np.maximum(0,np.maximum.reduce(neighbors)-h)
    out=np.rint(255*np.stack([.5+.5*dx/norm,.5+.5*dy/norm,
         up(np.clip(pore,0,1)),up(np.clip(rough,.08,1))**2,
         up(metal),np.maximum(.75,1-.80*cavity)],axis=-1)).astype(np.uint8)
    out[~mask]=NEUTRAL
    return out

def _connected(a):
    return a&(np.roll(a,1,0)|np.roll(a,-1,0)|np.roll(a,1,1)|np.roll(a,-1,1))

def bake(name,src,companion=None):
    if name not in NAMES:raise ValueError(name)
    _validate(name,src)
    if name in COMPANIONS:
        off=COMPANIONS[name]
        if companion is None:raise ValueError(f"{name}: validated companion required")
        _validate(off,companion)
        if not np.array_equal(src[:,:,3],companion[:,:,3]):raise ValueError("state pair changes native alpha")
        return bake(off,companion)
    r,g,b,alpha=src.astype(float).transpose(2,0,1);opaque=alpha==255
    r,g,b=(np.where(opaque,v,0) for v in (r,g,b))
    lum=.2126*r+.7152*g+.0722*b
    y,x=np.indices((16,16))
    metal=np.zeros((16,16))
    detail=.003
    if name in VAULT or name in TRIAL or name=='spawner':
        # Explicit blue-gray cage bars. Stone-like dark gray struts and
        # insulating jewel/status patches remain dielectric. Exclude bright
        # cyan/red/orange pigments from metallic mask.
        steel=(b>=g+8)&(g>=r+12)&(r>=16)&(r<=108)&(g<=142)
        stone=(abs(r-g)<16)&(abs(g-b)<19)&(lum>=42)
        marker=~steel&~stone & ((r-g>35)|(g-r>50)|(b-r>75))& (np.maximum.reduce((r,g,b))>=120)
        opening=(lum<19)&opaque
        if name=='spawner':
            # Actual cage bars, tiny violet weld detail retained dielectric.
            h=.075*steel-.055*opening
        else:
            h=.065*steel+.040*stone-.045*marker-.145*opening
        metal=steel.astype(float)
        rough=np.where(steel,.48,np.where(stone,.77,np.where(marker,.40,.82)))
        pore=np.where(steel,.035,np.where(stone,.40,np.where(marker,.065,.48)))
    elif name in ANCHOR:
        # Volcanic stone frame and purple inclusions; not a metal conductor.
        # The lower wall shares crying-obsidian texture motif; charge dial
        # only changes live light and leaves the geometry invariant.
        vein=(g<15)&(b>2*r)&(b>=85)
        inset=(lum<12)&opaque
        if 'side0' in name:inset|=((x>=5)&(x<=10)&(y>=2)&(y<=7)&(lum<36))
        h=-.06*vein-.095*inset
        rough=np.where(vein,.45,np.where(inset,.51,.36))
        pore=np.where(vein,.09,np.where(inset,.06,.018))
    elif name in SCULK:
        # Mineral/crystal on calibrated sensors, ivory bone-like growth on
        # shriekers/catalysts, cyan organic body. Their existing runtime
        # emission colors have no bearing on metallic response.
        crystal=(b>r+40)&(b>g+30)&(r>50)
        crystal|=(r>=250)&(g>=190)&(b>200)
        ivory=(r>=100)&(g>=r+5)&(b<=g)&~crystal
        nodules=(r<60)&(g>=100)&(b>=85)
        cavity=(lum<32)&opaque
        h=.10*crystal+.065*ivory+.028*_connected(nodules)-.055*_connected(cavity)
        rough=np.where(crystal,.33,np.where(ivory,.72,np.where(nodules,.51,.72)))
        pore=np.where(crystal,.025,np.where(ivory,.35,np.where(nodules,.20,.38)))
    elif name in TORCHES:
        # Shaft pigments are identical across normal flame-color variants.
        # Select actual wood palette (brown, moderate luminance); redstone
        # head and flame/bright cap are not metal, and never form relief.
        wood=(r>=50)&(r<=160)&(r-g>=10)&(g-b>=10)
        # Flame itself contributes no material geometry; preserve exact
        # matching shaft coordinates/noise across torch variants.
        h=np.zeros((16,16))
        rough=np.where(wood,.78,.61)
        pore=np.where(wood,.54,.075)
        return _pack(h,rough,metal,pore,'torch_shared',opaque,.002)
    else:
        # Cutout plants: fine skin and smooth fruit; no alpha-derived relief,
        # no fake AO or embossed translucent glow overlay.
        if name.startswith('cave_vines'):
            fruit=(r>150)&(r>g+25)&(r>b+50)|((r>200)&(g>180)&(b<130))
            stalk=(r>g)&~fruit
            h=.035*fruit+.012*stalk
            rough=np.where(fruit,.48,np.where(stalk,.68,.69))
            pore=np.where(fruit,.14,np.where(stalk,.36,.40))
        elif name=='glow_lichen':
            crust=(r>155)&(g>155)&opaque
            # Its delicate visible cutout shares the underlying block, so
            # avoid carving large faux stone cavities into the lichen.
            h=.014*crust
            rough=np.where(crust,.76,.82);pore=np.where(crust,.38,.52)
        else:
            cap=(g>=180)&(r>=150)&(b>=140)
            body=(g<130)&opaque
            h=.022*_connected(body)
            rough=np.where(cap,.49,.65);pore=np.where(cap,.12,.28)
        detail=.0015
    return _pack(h,rough,metal,pore,name,opaque,detail)

def bake_from_client(jar,name):
    def load(n):
        p=f'assets/minecraft/textures/block/{n}.png'
        if p+'.mcmeta' in jar.namelist():raise ValueError(f"{n}: animation or metadata unsupported")
        return np.array(Image.open(BytesIO(jar.read(p))).convert('RGBA'))
    src=load(name)
    return bake(name,src,load(COMPANIONS[name]) if name in COMPANIONS else None)
