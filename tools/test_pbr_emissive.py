"""Offline structural/state contracts for opaque emissive auxiliary PBR."""
import unittest
from pathlib import Path
from zipfile import ZipFile
from io import BytesIO
from hashlib import sha256
import numpy as np
from PIL import Image
from pbr_emissive import NAMES,BULB_STAGES,BULB_STATES,WINDOWS,INDICATOR,EXPOSED_BARE,COMPANIONS,CUTOUT_COMPANIONS,CANDLES,RAILS,bake,bake_from_client
from bake_vanilla_pbr import BASE_NAMES,FAMILIES,FAMILY_BAKERS
from report_pbr_inventory import model_refs, atlas_members

CLIENT=Path(__file__).resolve().parents[1]/'input/client-26.3.jar'
def fixture(rgb):
    src=np.zeros((16,16,4),dtype=np.uint8)
    src[:,:,:3]=rgb
    src[:,:,3]=255
    return src
def area(pixels,size):
    # Mean linear auxiliary channels; used only for offline material-mask
    # area checks. Runtime normals are separately renormalized in Java.
    step=64//size
    return pixels.astype(float).reshape(size,step,size,step,6).mean(axis=(1,3))
def load(z,n):
    return np.array(Image.open(BytesIO(z.read(f'assets/minecraft/textures/block/{n}.png'))).convert('RGBA'))

class Emissive(unittest.TestCase):
    def test_registration(self):
        self.assertEqual(len(NAMES),len(set(NAMES)))
        self.assertEqual(len(NAMES),53)
        self.assertFalse(set(NAMES)&set(BASE_NAMES))
        self.assertFalse(set(NAMES)&{n for names,b in FAMILIES if b is not bake for n in names})
        self.assertTrue(all(FAMILY_BAKERS.get(n,bake) is bake for n in NAMES))
        self.assertEqual(int(WINDOWS.sum()),108)
        self.assertEqual(int(INDICATOR.sum()),4)
        self.assertEqual(int(EXPOSED_BARE.sum()),85)
        self.assertFalse(np.any(WINDOWS&INDICATOR))
        self.assertFalse(np.any(WINDOWS&EXPOSED_BARE))
        self.assertFalse(np.any(INDICATOR&EXPOSED_BARE))

    def test_bulb_partition_and_mips(self):
        src=fixture((255,247,210))
        for stage in BULB_STAGES:
            expected=~(WINDOWS|INDICATOR) if not stage else EXPOSED_BARE if stage=='exposed_' else np.zeros_like(WINDOWS)
            with self.subTest(stage=stage):
                outputs=[bake(stage+'copper_bulb'+s,src) for s in BULB_STATES]
                for o in outputs:
                    self.assertTrue(np.array_equal(o,outputs[0]))
                    self.assertTrue(np.array_equal(area(o,16)[:,:,4],255*expected))
                    self.assertAlmostEqual(area(o,8)[:,:,4].mean(),255*expected.mean())
                    self.assertAlmostEqual(area(o,4)[:,:,4].mean(),255*expected.mean())
                    self.assertTrue(np.all(area(o,16)[:,:,4][WINDOWS|INDICATOR]==0))

    def test_signal_pair_state_independent(self):
        src=fixture((200,200,200))
        for n in ('comparator','repeater'):
            other=fixture((240,0,0))
            self.assertTrue(np.array_equal(bake(n,src),bake(n+'_on',other)))
            self.assertFalse(np.any(bake(n,src)[:,:,4]))
        for n in (*COMPANIONS,*CUTOUT_COMPANIONS):
            with self.assertRaises(ValueError): bake(n,src)

    def test_alpha_and_unknown_guard(self):
        src=fixture((215,174,90));src[0,0,3]=0
        with self.assertRaises(ValueError): bake('shroomlight',src)
        with self.assertRaises(ValueError): bake('sea_lantern',fixture((255,255,255)))

    @unittest.skipUnless(CLIENT.exists(),"official local client unavailable")
    def test_actual_pairs_and_masks(self):
        with ZipFile(CLIENT) as z:
            base=load(z,'copper_bulb'); lit=load(z,'copper_bulb_lit')
            self.assertTrue(np.array_equal(np.any(base!=lit,axis=2),WINDOWS))
            self.assertTrue(np.array_equal(np.any(base!=load(z,'copper_bulb_powered'),axis=2),INDICATOR))
            exposed=load(z,'exposed_copper_bulb')[:,:,:3].astype(float)
            r,g,b=exposed.transpose(2,0,1)
            self.assertTrue(np.array_equal((r-g>=28)&~WINDOWS&~INDICATOR,EXPOSED_BARE))
            hashes=set()
            for stage in BULB_STAGES:
                n=stage+'copper_bulb'
                outputs=[]
                for state in BULB_STATES:
                    source=load(z,n+state)
                    hashes.add(sha256(source.tobytes()).hexdigest())
                    outputs.append(bake(n+state,source))
                self.assertTrue(all(np.array_equal(outputs[0],o) for o in outputs))
            self.assertEqual(len(hashes),16)
            lamp=load(z,'redstone_lamp'); on=load(z,'redstone_lamp_on')
            self.assertTrue(np.array_equal(lamp[:,:,0]==49,on[:,:,0]==59))
            self.assertTrue(np.array_equal(bake('redstone_lamp',lamp),bake('redstone_lamp_on',on)))
            for face in ('side','top'):
                names=[c+'_froglight_'+face for c in ('ochre','verdant','pearlescent')]
                outputs=[bake(n,load(z,n)) for n in names]
                self.assertTrue(all(np.array_equal(outputs[0],o) for o in outputs))

    @unittest.skipUnless(CLIENT.exists(),"official local client unavailable")
    def test_companions_and_signals(self):
        from bake_vanilla_pbr import bake as base_bake
        with ZipFile(CLIENT) as z:
            for off,on,delta in [('comparator','comparator_on',22),('repeater','repeater_on',16),
                                 ('observer_back','observer_back_on',50),('furnace_front','furnace_front_on',36),
                                 ('carved_pumpkin','jack_o_lantern',104)]:
                a,b=load(z,off),load(z,on)
                self.assertEqual(np.any(a!=b,axis=2).sum(),delta)
                self.assertNotEqual(sha256(a.tobytes()).digest(),sha256(b.tobytes()).digest())
                existing=base_bake(off,a) if on in COMPANIONS else bake(off,a)
                self.assertTrue(np.array_equal(existing,bake_from_client(z,on)))
            off=load(z,'carved_pumpkin');r,g,b=off[:,:,:3].astype(float).transpose(2,0,1)
            cavity=(r<110)&(g<55)&(r>g*1.2)
            bright=load(z,'jack_o_lantern')[:,:,0]>=250
            self.assertEqual(cavity.sum(),82)
            self.assertEqual(bright.sum(),77)
            self.assertFalse(np.any(bright&~cavity))

    @unittest.skipUnless(CLIENT.exists(),"official local client unavailable")
    def test_cutout_companion_state_and_hidden_rgb(self):
        from pbr_cutout import bake as cutout, NEUTRAL
        with ZipFile(CLIENT) as z:
            for name,off in CUTOUT_COMPANIONS.items():
                with self.subTest(name=name):
                    a,b=load(z,name),load(z,off)
                    self.assertNotEqual(sha256(a.tobytes()).digest(),sha256(b.tobytes()).digest())
                    self.assertTrue(np.array_equal(a[:,:,3],b[:,:,3]))
                    visible=a[:,:,3]>0
                    count=visible.sum()
                    self.assertEqual(count,21 if off in CANDLES else 172 if off=='powered_rail' else 156)
                    o=bake_from_client(z,name)
                    self.assertTrue(np.array_equal(o,cutout(off,b)))
                    up=visible.repeat(4,0).repeat(4,1)
                    self.assertTrue(np.all(o[~up]==NEUTRAL))
                    # RGB hidden behind alpha may not affect generated maps.
                    hidden=b.copy();hidden[~visible,:3]=255
                    self.assertTrue(np.array_equal(o,bake(name,a,hidden)))
                    bad=a.copy(); bad[0,0,3]=255-bad[0,0,3]
                    with self.assertRaises(ValueError):bake(name,bad,b)

    @unittest.skipUnless(CLIENT.exists(),"official local client unavailable")
    def test_actual_models_and_payload(self):
        with ZipFile(CLIENT) as z:
            files=set(z.namelist()); atlas,_=atlas_members(z,files)
            refs,_,translucent,_=model_refs(z,files)
            for n in NAMES:
                with self.subTest(n=n):
                    k=f'block/{n}'; p=f'assets/minecraft/textures/{k}.png'
                    self.assertIn(k,atlas);self.assertTrue(refs[k])
                    self.assertNotIn(k,translucent);self.assertNotIn(p+'.mcmeta',files)
                    src=load(z,n);copy=src.copy()
                    o=bake_from_client(z,n);self.assertEqual(o.shape,(64,64,6));self.assertEqual(o.dtype,np.uint8)
                    self.assertTrue(np.array_equal(src,copy))
                    self.assertTrue(np.array_equal(o,bake_from_client(z,n)))
                    self.assertGreaterEqual(o[:,:,5].min(),166)
                    xy=o[:,:,:2].astype(float)/127.5-1
                    self.assertLessEqual(np.sum(xy**2,axis=2).max(),1.01)
                    if 'bulb' not in n and n not in CUTOUT_COMPANIONS:self.assertFalse(np.any(o[:,:,4]))
if __name__=='__main__':unittest.main()
