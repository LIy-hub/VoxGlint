"""Independent material and official Minecraft texture/model contracts."""
import json
import unittest
from zipfile import ZipFile
from pathlib import Path
from io import BytesIO
import numpy as np
from PIL import Image

from pbr_metal_more import NAMES,bake
from bake_vanilla_pbr import BASE_NAMES, FAMILIES, FAMILY_BAKERS

CLIENT=Path(__file__).resolve().parents[1]/'input/client-26.3.jar'

def fixture(rgb):
    src=np.zeros((16,16,4),dtype=np.uint8)
    src[:,:,:3]=rgb
    src[:,:,3]=255
    return src

class MetalMore(unittest.TestCase):
    def test_registration(self):
        self.assertEqual(len(NAMES),len(set(NAMES)))
        self.assertFalse(set(NAMES) & set(BASE_NAMES))
        self.assertFalse(set(NAMES) & {n for names, baker in FAMILIES if baker is not bake for n in names})
        self.assertTrue(all(FAMILY_BAKERS.get(n,bake) is bake for n in NAMES))

    def test_partition(self):
        src=fixture((83,81,81))
        src[:4,0:4,:3]=(165,165,165)
        src[:4,4:8,:3]=(159,132,77)
        out=bake('piston_side',src)
        self.assertTrue(np.all(out[:16,:16,4]==255))
        self.assertTrue(np.all(out[:16,16:32,4]==0))
        self.assertFalse(np.any(out[16:,:,4]))
        self.assertGreater(out[5,27,2],out[5,5,2])
        src=fixture((47,48,55));src[4:8,4:8,:3]=(74,31,26)
        out=bake('smithing_table_front',src)
        self.assertEqual(out[0,0,4],255)
        self.assertEqual(out[20,20,4],0)
        for n in ['dispenser_front','dropper_front_vertical','observer_top','piston_bottom']:
            self.assertFalse(np.any(bake(n,src)[:,:,4]))

    def test_wooden_bottom(self):
        src=fixture((66,28,23))
        src[:,1,:3]=(47,20,17)
        src[:2,:2,:3]=(26,27,30)
        out=bake('smithing_table_bottom',src)
        self.assertFalse(np.any(out[:,:,4]))
        self.assertGreater(out[24,5,2],out[24,24,2])
        self.assertLess(out[24,5,5],out[24,24,5])

    def test_crafter_contacts(self):
        src=fixture((123,123,123))
        src[4:8,4:8,:3]=(63,18,22)
        src[8:12,4:8,:3]=(159,132,77)
        out=bake('crafter_top',src)
        self.assertEqual(out[0,0,4],255)
        self.assertEqual(out[20,20,4],0)
        self.assertEqual(out[36,20,4],0)

    def test_input_guards(self):
        src=fixture((83,81,81));src[0,0,3]=0
        with self.assertRaises(ValueError):bake('smoker_bottom',src)
        with self.assertRaises(ValueError):bake('smoker_on',fixture((80,80,80)))

    @unittest.skipUnless(CLIENT.exists(),"official local client unavailable")
    def test_client(self):
        with ZipFile(CLIENT) as z:
            all_names=set(z.namelist())
            refs=set()
            for p in all_names:
                if p.startswith('assets/minecraft/models/block/') and p.endswith('.json'):
                    v=json.loads(z.read(p)).get('textures') or {}
                    for s in v.values():
                        if isinstance(s,str) and '/'+s.rsplit('/',1)[-1] in s:
                            refs.add(s.removeprefix('minecraft:').removeprefix('block/'))
            for n in NAMES:
                with self.subTest(n=n):
                    p=f'assets/minecraft/textures/block/{n}.png'
                    self.assertNotIn(p+'.mcmeta',all_names)
                    self.assertIn(n,refs)
                    source=np.array(Image.open(BytesIO(z.read(p))).convert('RGBA'))
                    self.assertEqual(source.shape,(16,16,4))
                    self.assertTrue(np.all(source[:,:,3]==255))
                    out=bake(n,source)
                    self.assertEqual(out.shape,(64,64,6))
                    self.assertEqual(out.dtype,np.uint8)
                    self.assertTrue(np.array_equal(out,bake(n,source)))
                    xy=out[:,:,:2].astype(float)/127.5-1
                    self.assertLessEqual(np.sum(xy**2,axis=2).max(),1.01)
                    self.assertGreaterEqual(out[:,:,5].min(),166)

if __name__=='__main__': unittest.main()
