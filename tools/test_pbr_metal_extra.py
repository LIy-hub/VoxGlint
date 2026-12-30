"""Offline contracts for opaque material additions; optionally check official jar."""
import unittest
from pathlib import Path
from zipfile import ZipFile
from io import BytesIO

import numpy as np
from PIL import Image
from pbr_metal_extra import NAMES,bake
from bake_vanilla_pbr import BASE_NAMES, FAMILIES, FAMILY_BAKERS

CLIENT=Path(__file__).resolve().parents[1]/'input/client-26.3.jar'

def fixture(rgb):
    src=np.empty((16,16,4), np.uint8);src[:,:,:3]=rgb;src[:,:,3]=255
    return src

class MetalExtra(unittest.TestCase):
    def test_registration(self):
        self.assertEqual(len(NAMES),len(set(NAMES)))
        self.assertFalse(set(NAMES) & set(BASE_NAMES))
        self.assertFalse(set(NAMES) & {n for names, baker in FAMILIES if baker is not bake for n in names})
        self.assertTrue(all(FAMILY_BAKERS.get(n, bake) is bake for n in NAMES))
        self.assertFalse(any('on'==n.split('_')[-1] for n in NAMES))

    def test_material_regions(self):
        src=fixture((49,44,54));src[4:8,4:8,:3]=(218,145,15)
        out=bake('gilded_blackstone',src)
        self.assertTrue(np.all(out[16:32,16:32,4]==255))
        host=out[:,:,4].copy();host[16:32,16:32]=0
        self.assertFalse(np.any(host))
        self.assertGreater(out[0,0,3],out[20,20,3])
        for n in ('lodestone_top','reinforced_deepslate_side'):
            self.assertFalse(np.any(bake(n,src)[:,:,4]))

    def test_patina_hardware(self):
        src=fixture((79,171,144));src[3:6,4:6,:3]=(51,51,51)
        out=bake('oxidized_copper_door_bottom',src)
        self.assertEqual(out[13,17,4],255)
        self.assertEqual(out[30,30,4],0)
        self.assertGreater(out[30,30,2],out[13,17,2])

    def test_guard_and_normal_bounds(self):
        src=fixture((80,80,80));src[4:8,:,0]=20
        out=bake('anvil',src);self.assertEqual(out.shape,(64,64,6))
        self.assertEqual(out.dtype,np.uint8)
        xy=out[:,:,:2].astype(float)/127.5-1
        self.assertLessEqual(np.max(np.sum(xy**2,axis=2)),1.01)
        self.assertTrue(np.array_equal(out,bake('anvil',src)))
        src[0,0,3]=0
        with self.assertRaises(ValueError): bake('anvil',src)

    @unittest.skipUnless(CLIENT.exists(),"official local client unavailable")
    def test_minecraft_client(self):
        with ZipFile(CLIENT) as z:
            for n in NAMES:
                with self.subTest(n=n):
                    src=np.array(Image.open(BytesIO(z.read(f'assets/minecraft/textures/block/{n}.png'))).convert('RGBA'))
                    self.assertEqual(src.shape,(16,16,4))
                    self.assertTrue(np.all(src[:,:,3]==255))
                    out=bake(n,src)
                    self.assertEqual(out.shape,(64,64,6))
                    self.assertEqual(out.dtype,np.uint8)
                    self.assertTrue(np.array_equal(out,bake(n,src)))
                    self.assertGreaterEqual(out[:,:,5].min(),166)

if __name__=='__main__':
    unittest.main()
